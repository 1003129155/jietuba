#include "ocr/bundled_runtime.h"
#include "ocr/dylib_version.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace jietuba;
using bundled_runtime::SeedResult;

namespace {
QByteArray read_all(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void write_all(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(bytes);
}

QByteArray words(std::initializer_list<quint32> values, bool big = false) {
    QByteArray bytes;
    for (quint32 value : values)
        for (int i = 0; i < 4; ++i) bytes.append(char(value >> (8 * (big ? 3 - i : i))));
    return bytes;
}

// A 64-bit Mach-O header with one unrelated load command and then LC_ID_DYLIB.
QByteArray thin_dylib(quint32 cpu, quint32 version) {
    return words({0xfeedfacf, cpu, 0, 6, 2, 16 + 24, 0, 0}) + words({0x19, 16, 0, 0}) + words({0xd, 24, 24, 0, version, 0x00010000});
}

std::optional<quint32> version_of(QByteArray bytes) {
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    return arm64_dylib_version(buffer);
}
}

// The full package's exe puts its embedded onnxruntime.dll into models/ when none is usable.
class BundledRuntimeTests : public QObject {
    Q_OBJECT
private slots:
    // macOS tells an ONNX Runtime's version by the number inside the library.
    void aDylibsVersionIsReadFromItsArm64Code() {
        constexpr quint32 ARM64 = 0x0100000c, X86_64 = 0x01000007;
        QCOMPARE(version_of(thin_dylib(ARM64, 0x00011804)), std::optional<quint32>(0x00011804));
        QVERIFY(!version_of(thin_dylib(X86_64, 0x00011804)));
        // Universal: x86_64 at 64, arm64 at 160.
        const auto slice = [](const QByteArray &bytes) { return bytes + QByteArray(96 - bytes.size(), '\0'); };
        QByteArray universal = words({0xcafebabe, 2, X86_64, 3, 64, 96, 4, ARM64, 0, 160, 96, 4}, true);
        universal += QByteArray(64 - universal.size(), '\0') + slice(thin_dylib(X86_64, 0x00010100)) + slice(thin_dylib(ARM64, 0x00011900));
        QCOMPARE(version_of(universal), std::optional<quint32>(0x00011900));
        QVERIFY(!version_of(words({0xcafebabe, 1, X86_64, 3, 64, 96, 4}, true)));
        QVERIFY(!version_of({}));
        QVERIFY(!version_of("MZ"));
        // Cut off inside the load commands.
        QVERIFY(!version_of(thin_dylib(ARM64, 0x00011804).left(60)));
    }

    void aBuildWithoutTheResourceEmbedsNothingAndWritesNothing() {
        QVERIFY(bundled_runtime::data().isEmpty());
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const auto restore = qScopeGuard([] { ppocr_models::set_models_root_for_test({}); });
        QString error;
        QCOMPARE(bundled_runtime::seed_embedded(&error), SeedResult::Unneeded);
        QVERIFY(QDir(models.path()).isEmpty());
        // Nothing to write, so a missing DLL stays missing rather than becoming an empty file.
        QCOMPARE(bundled_runtime::seed({}, QDir(models.path()).filePath("onnxruntime.dll")), SeedResult::Unneeded);
        QVERIFY(QDir(models.path()).isEmpty());
    }

    void aMissingDllIsWrittenWholeIntoAFolderThatDoesNotExistYet() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = QDir(dir.path()).filePath("models/onnxruntime.dll");
        QCOMPARE(bundled_runtime::seed("bytes", path), SeedResult::Written);
        QCOMPARE(read_all(path), QByteArray("bytes"));
        // The temporary file of the atomic write is gone.
        QCOMPARE(QDir(QFileInfo(path).absolutePath()).entryList(QDir::Files).size(), 1);
    }

    void anUnusableDllIsReplaced() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = QDir(dir.path()).filePath("onnxruntime.dll");
        // No version resource: not an ONNX Runtime this build can load.
        write_all(path, "MZ");
        QVERIFY(!ppocr_runtime_supported(path));
        QCOMPARE(bundled_runtime::seed("replacement", path), SeedResult::Written);
        QCOMPARE(read_all(path), QByteArray("replacement"));
    }

    void aUsableDllIsLeftAlone() {
        const QString pack = QDir(QCoreApplication::applicationDirPath()).filePath("models/onnxruntime.dll");
        if (!QFileInfo::exists(pack) || !ppocr_runtime_supported(pack)) QSKIP("No usable onnxruntime.dll next to the test executable; set JIETUBA_PPOCR_MODELS for the OCR tests.");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = QDir(dir.path()).filePath("onnxruntime.dll");
        QVERIFY(QFile::copy(pack, path));
        const QByteArray before = read_all(path);
        QCOMPARE(bundled_runtime::seed("replacement", path), SeedResult::Unneeded);
        QCOMPARE(read_all(path), before);
    }

    void aFailedWriteSaysWhy() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // The "folder" is a file, so neither it nor the DLL inside can be created.
        const QString blocker = QDir(dir.path()).filePath("models");
        write_all(blocker, "x");
        QString error;
        QCOMPARE(bundled_runtime::seed("bytes", QDir(blocker).filePath("onnxruntime.dll"), &error), SeedResult::Failed);
        QVERIFY(!error.isEmpty());
        QCOMPARE(read_all(blocker), QByteArray("x"));
    }

    void aWritableModelsFolderLeavesTheFallbackUntouched() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString primary = QDir(dir.path()).filePath("models/onnxruntime.dll");
        const QString fallback = QDir(dir.path()).filePath("runtime/onnxruntime.dll");
        QString written;
        QCOMPARE(bundled_runtime::seed_with_fallback("bytes", primary, fallback, &written), SeedResult::Written);
        QCOMPARE(written, primary);
        QCOMPARE(read_all(primary), QByteArray("bytes"));
        QVERIFY(!QFileInfo::exists(fallback));
    }

    void aModelsFolderThatCannotBeWrittenFallsBack() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString blocker = QDir(dir.path()).filePath("models");
        write_all(blocker, "x");
        const QString fallback = QDir(dir.path()).filePath("runtime/x64/onnxruntime.dll");
        QString written, error;
        QCOMPARE(bundled_runtime::seed_with_fallback("bytes", QDir(blocker).filePath("onnxruntime.dll"), fallback, &written, &error), SeedResult::Written);
        QCOMPARE(written, fallback);
        QVERIFY(error.isEmpty());
        QCOMPARE(read_all(fallback), QByteArray("bytes"));
    }

    void bothFailuresAreReported() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString blocker = QDir(dir.path()).filePath("blocker");
        write_all(blocker, "x");
        QString written, error;
        QCOMPARE(bundled_runtime::seed_with_fallback("bytes", QDir(blocker).filePath("a/onnxruntime.dll"), QDir(blocker).filePath("b/onnxruntime.dll"), &written, &error),
                 SeedResult::Failed);
        QVERIFY(written.isEmpty());
        QVERIFY(error.contains("; "));
    }

    void theFallbackIsDefaultedUnderLocalAppData() {
#ifndef Q_OS_WIN
        QSKIP("the app bundle carries the runtime");
#endif
        const QString fallback = QDir::fromNativeSeparators(ppocr_models::fallback_runtime_path());
        QVERIFY(fallback.startsWith(QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA")) + "/Jietuba/runtime/"));
        QVERIFY(fallback.endsWith("/onnxruntime.dll"));
    }

    void theLoadedRuntimeIsTheFallbackOnlyWhenModelsHasNoUsableOne() {
        const QString pack = QDir(QCoreApplication::applicationDirPath()).filePath("models/onnxruntime.dll");
        if (!QFileInfo::exists(pack) || !ppocr_runtime_supported(pack)) QSKIP("No usable onnxruntime.dll next to the test executable; set JIETUBA_PPOCR_MODELS for the OCR tests.");
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const QString fallback = ppocr_models::fallback_runtime_path();
        const auto restore = qScopeGuard([fallback] {
            ppocr_models::set_models_root_for_test({});
            QFile::remove(fallback);
        });
        const QString primary = QDir(models.path()).filePath("onnxruntime.dll");
        // Neither usable: the models/ path, where a download would put it.
        QCOMPARE(ppocr_models::runtime_path(), primary);
        QVERIFY(ppocr_models::supported_runtime_path().isEmpty());
        write_all(primary, "invalid DLL");
        QVERIFY(ppocr_models::supported_runtime_path().isEmpty());
        QVERIFY(QDir().mkpath(QFileInfo(fallback).absolutePath()));
        QVERIFY(QFile::copy(pack, fallback));
        QCOMPARE(ppocr_models::runtime_path(), fallback);
        QCOMPARE(ppocr_models::supported_runtime_path(), fallback);
        // A usable DLL in models/ wins over the fallback.
        QVERIFY(QFile::remove(primary));
        QVERIFY(QFile::copy(pack, primary));
        QCOMPARE(ppocr_models::runtime_path(), primary);
        QCOMPARE(ppocr_models::supported_runtime_path(), primary);
    }
};

QTEST_GUILESS_MAIN(BundledRuntimeTests)
#include "test_bundled_runtime.moc"
