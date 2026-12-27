#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "pin/ocr_text_layout.h"
#include "pin/pin_ocr_manager.h"
#include "settings/tool_settings.h"
#include "text_recognition/recognizer.h"
#include "translation/translation_manager.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QPainter>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QtMath>
#include <algorithm>
#include <functional>
#include <memory>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#include <psapi.h>
#endif

using namespace jietuba;

namespace {
#ifdef Q_OS_WIN
// "major.minor.build.private" from a file's version resource; empty without one.
QString file_version(const QString &path) {
    const auto file = QDir::toNativeSeparators(path).toStdWString();
    DWORD ignored = 0;
    std::vector<char> data(GetFileVersionInfoSizeW(file.c_str(), &ignored));
    VS_FIXEDFILEINFO *info = nullptr;
    UINT length = 0;
    if (data.empty() || !GetFileVersionInfoW(file.c_str(), 0, static_cast<DWORD>(data.size()), data.data())
        || !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void **>(&info), &length) || !info)
        return {};
    return QString("%1.%2.%3.%4").arg(HIWORD(info->dwFileVersionMS)).arg(LOWORD(info->dwFileVersionMS)).arg(HIWORD(info->dwFileVersionLS)).arg(LOWORD(info->dwFileVersionLS));
}
#endif

// One line of text centred on white, turned clockwise by degrees on a square big enough to hold it.
QImage text_image(const QString &text, int degrees = 0) {
    QImage image(degrees == 0 ? QSize(640, 160) : QSize(760, 760), QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    painter.setPen(Qt::black);
    QFont font("Arial");
    font.setPixelSize(56);
    painter.setFont(font);
    painter.translate(image.width() / 2.0, image.height() / 2.0);
    painter.rotate(degrees);
    painter.drawText(QRectF(-320, -80, 640, 160), Qt::AlignCenter, text);
    painter.end();
    return image;
}

QString recognized_text(const OcrResult &result) {
    QStringList texts;
    for (const auto &line : result.data) texts << line.text;
    return texts.join(' ');
}

// A line box of width x height whose top-left corner is at top_left, rising by degrees to the right:
// corners from the top-left clockwise, as both engines give them.
OcrLine tilted_line(const QString &text, QPointF top_left, double width, double height, double degrees) {
    const double radians = qDegreesToRadians(degrees);
    const QPointF along(std::cos(radians), -std::sin(radians)), down(std::sin(radians), std::cos(radians));
    return OcrLine{{top_left, top_left + along * width, top_left + along * width + down * height, top_left + down * height}, text};
}

// One block per line, laid out by lines spaced line_step apart down the page's own axis.
OcrResult tilted_paragraph(int lines, double width, double degrees, double line_step = 28) {
    const double radians = qDegreesToRadians(degrees);
    const QPointF down(std::sin(radians), std::cos(radians));
    OcrResult result;
    for (int i = 0; i < lines; ++i) result.data.append(tilted_line(QString("line %1").arg(i + 1), QPointF(300, 300) + down * line_step * i, width, 20, degrees));
    return result;
}

QStringList line_texts(const QVector<OcrTextLine> &lines) {
    QStringList texts;
    for (const auto &line : lines) texts << line.text;
    return texts;
}

// A line of text with its baseline starting at a point.
struct PlacedText {
    QPointF at;
    QString text;
};

// Black Arial text on a white page.
QImage draw_page(QSize size, int pixel_size, const QVector<PlacedText> &texts) {
    QImage page(size, QImage::Format_RGB32);
    page.fill(Qt::white);
    QPainter painter(&page);
    painter.setPen(Qt::black);
    QFont font("Arial");
    font.setPixelSize(pixel_size);
    painter.setFont(font);
    for (const auto &placed : texts) painter.drawText(placed.at, placed.text);
    painter.end();
    return page;
}

// A screen full of numbered lines in three columns, three sizes apart.
QVector<PlacedText> screen_lines(QSize size, int pixel_size) {
    QVector<PlacedText> texts;
    for (int y = pixel_size * 2; y < size.height() - pixel_size; y += pixel_size * 3)
        for (int column = 0; column < 3; ++column)
            texts.append({QPointF(20 + size.width() / 3.0 * column, y), QString("Line %1 of the screen").arg(texts.size() + 1)});
    return texts;
}

// A scrolling capture: 280 numbered lines of 16px text 32 pixels apart, 1080 wide.
QVector<PlacedText> long_capture_lines() {
    QVector<PlacedText> texts;
    for (int i = 0; i < 280; ++i) texts.append({QPointF(24, 26 + 32 * i), QString("%1. Every line of the long capture reads back %2").arg(i + 1).arg((i * 37) % 1000)});
    return texts;
}

QSet<QString> read_lines(const OcrResult &result) {
    QSet<QString> read;
    for (const auto &line : result.data) read.insert(line.text);
    return read;
}

// Listing a model only checks that its files exist; without a runtime they are never opened.
void write_placeholder_model(const QString &root) {
    const QDir folder(QDir(root).filePath("placeholder"));
    QVERIFY(QDir().mkpath(folder.path()));
    for (const char *name : {"det.onnx", "rec.onnx"}) {
        QFile file(folder.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
    }
    QFile manifest(folder.filePath("model.json"));
    QVERIFY(manifest.open(QIODevice::WriteOnly));
    manifest.write(R"({"name": "placeholder", "det": "det.onnx", "rec": "rec.onnx"})");
}
}

// Engine choice, loading, recognition and release. PP-OCR needs its pack (models and
// onnxruntime.dll) next to the executable; JIETUBA_PPOCR_MODELS names a folder to copy it from.
class OcrManagerTests : public QObject {
    Q_OBJECT
private:
    QTemporaryDir dir_;
    QSettings *settings_ = nullptr;
    bool ppocr_ = false;

    using SnippingToolPackage = std::optional<std::pair<QString, QString>>;
    // A package holding the stand-in oneocr.dll. The full name carries the process id: engine
    // copies are cached by full name, and one left by an earlier run must not be reused.
    static SnippingToolPackage fake_package(const QTemporaryDir &packages, const QString &name) {
        const QDir source(QDir(packages.path()).filePath(name));
        if (!QDir().mkpath(source.path()) || !QFile::copy(QDir(JIETUBA_FAKE_ONEOCR_FULL_DIR).filePath("oneocr.dll"), source.filePath("oneocr.dll"))) return std::nullopt;
        for (const char *file : {"oneocr.onemodel", "onnxruntime.dll"}) {
            QFile placeholder(source.filePath(file));
            if (!placeholder.open(QIODevice::WriteOnly)) return std::nullopt;
        }
        return std::make_pair(QString("Fake.Oneocr.%1_1.0.0.0_x64__test%2").arg(name).arg(QCoreApplication::applicationPid()), source.path());
    }
private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        settings_ = new QSettings(dir_.filePath("settings.ini"), QSettings::IniFormat, this);
        get_tool_settings_manager(settings_);
#ifdef Q_OS_WIN
        QVERIFY(QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/arial.ttf")) >= 0);
        QVERIFY(QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/msyh.ttc")) >= 0);
#endif
        const QString source = qEnvironmentVariable("JIETUBA_PPOCR_MODELS");
        const QDir target(QDir(QCoreApplication::applicationDirPath()).filePath("models"));
        if (!source.isEmpty()) {
            QDir().mkpath(target.path());
            for (const char *name : {"PP-OCRv6_det_small.onnx", "PP-OCRv6_rec_small.onnx", "onnxruntime.dll"})
                if (!target.exists(name) && QDir(source).exists(name)) QVERIFY(QFile::copy(QDir(source).filePath(name), target.filePath(name)));
        }
        ppocr_ = get_ppocr_status() == "available";
        // A pack that was named but does not load would skip every PP-OCR case unnoticed.
        QVERIFY2(source.isEmpty() || ppocr_, qPrintable("JIETUBA_PPOCR_MODELS does not hold a usable pack: " + get_ppocr_status()));
    }

    void cleanup() { release_ocr_engine(); }

    void enginesResolveByPreference() {
        auto &ocr = OCRManager::instance();
        const auto engines = get_available_engines();
        QCOMPARE(is_ocr_available(), !engines.isEmpty());
        QCOMPARE(ocr.resolve_engine(OCRManager::ENGINE_AUTO), engines.isEmpty() ? std::nullopt : std::optional<QString>(engines.front()));
        QCOMPARE(ocr.resolve_engine("tesseract"), std::nullopt);
        QVERIFY(!set_ocr_engine("tesseract"));
        // With no engine at all, a missing choice has nothing to fall back to and reports why.
        set_oneocr_available_for_test(false);
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const auto restore = qScopeGuard([] {
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
            set_ocr_engine(OCRManager::ENGINE_AUTO);
        });
        QVERIFY(!set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        QVERIFY(ocr.get_last_error().contains("PP-OCR"));
        QVERIFY(!initialize_ocr(OCRManager::ENGINE_PP_RUST));
        QCOMPARE(recognize_text(text_image("x")).code, -1);
        QVERIFY(!set_ocr_engine(OCRManager::ENGINE_ONEOCR));
        QVERIFY(!ocr.get_last_error().isEmpty());
        QCOMPARE(get_ocr_memory_status(), QString::fromUtf8("未初始化"));
    }

    void anUnavailablePpocrChoiceFallsBackToTheSnippingTool_data() {
        QTest::addColumn<bool>("has_model");
        QTest::newRow("missing model") << false;
        QTest::newRow("missing runtime") << true;
    }

    void anUnavailablePpocrChoiceFallsBackToTheSnippingTool() {
#ifndef Q_OS_WIN
        QSKIP("the Snipping Tool engine is a Windows component");
#else
        QFETCH(bool, has_model);
        QTemporaryDir models, packages;
        QVERIFY(models.isValid());
        QVERIFY(packages.isValid());
        const auto installed = fake_package(packages, "fallback");
        QVERIFY(installed);
        ppocr_models::set_models_root_for_test(models.path());
        int lookups = 0;
        const auto restore = qScopeGuard([] {
            release_ocr_engine();
            ppocr_models::set_models_root_for_test({});
            set_snipping_tool_finder_for_test({});
            set_ppocr_model({});
            set_ocr_engine(OCRManager::ENGINE_AUTO);
        });
        if (has_model) write_placeholder_model(models.path());
        set_ppocr_model("placeholder");
        set_snipping_tool_finder_for_test([&] { ++lookups; return installed; });
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        QVERIFY(lookups > 0);
        QCOMPARE(get_current_engine(), std::optional<QString>(OCRManager::ENGINE_ONEOCR));
        QCOMPARE(recognize_text(text_image("Fallback")).code, 100);
#endif
    }

    // A tilted paragraph keeps its lines and their order: lines are told apart across the page's
    // own direction, not by their upright bounding boxes, which grow taller with the tilt.
    void tiltedLinesStayApartInReadingOrder() {
        const QStringList expected{"line 1", "line 2", "line 3", "line 4"};
        QStringList wrong;
        for (const double width : {200.0, 400.0, 800.0}) {
            for (const double degrees : {0.0, 3.0, -3.0, 10.0, -10.0, 30.0, -30.0}) {
                auto result = tilted_paragraph(4, width, degrees);
                std::reverse(result.data.begin(), result.data.end());
                const auto texts = line_texts(group_ocr_lines(result));
                if (texts != expected) wrong << QString("%1px at %2: %3").arg(width).arg(degrees).arg(texts.join(" | "));
            }
        }
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong.join("; ")));
        // A line found as two blocks, one sitting 3px higher, is one line read from the left.
        for (const double degrees : {0.0, 10.0, -10.0}) {
            OcrResult result;
            const double radians = qDegreesToRadians(degrees);
            const QPointF along(std::cos(radians), -std::sin(radians)), down(std::sin(radians), std::cos(radians));
            result.data = {tilted_line("world", QPointF(300, 300) + along * 220 - down * 3, 180, 20, degrees),
                tilted_line("hello", QPointF(300, 300), 200, 20, degrees), tilted_line("next", QPointF(300, 300) + down * 28, 300, 20, degrees)};
            const auto texts = line_texts(group_ocr_lines(result));
            QVERIFY2(texts == QStringList({"hello world", "next"}), qPrintable(QString("%1: %2").arg(degrees).arg(texts.join(" | "))));
        }
    }

    // The pack's onnxruntime.dll is judged by its version resource, before anything loads it.
    void ppocrRuntimeNeedsOnnxRuntimeOneTwentyFourOrLater() {
#ifndef Q_OS_WIN
        QSKIP("the runtime is judged by a Windows version resource");
#else
        QVERIFY(!ppocr_runtime_supported(dir_.filePath("absent.dll")));
        QFile fake(dir_.filePath("onnxruntime.dll"));
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("MZ");
        fake.close();
        QVERIFY(!ppocr_runtime_supported(fake.fileName()));
        // A DLL whose version is not ONNX Runtime 1.x.
        QVERIFY(!ppocr_runtime_supported(QDir(qEnvironmentVariable("WINDIR")).filePath("System32/kernel32.dll")));
        // Windows 11 ships an ONNX Runtime 1.17 with Windows ML.
        const QString system = QDir(qEnvironmentVariable("WINDIR")).filePath("System32/onnxruntime.dll");
        const QString version = QFileInfo::exists(system) ? file_version(system) : QString();
        if (version.startsWith("1.17.")) QVERIFY(!ppocr_runtime_supported(system));
        if (ppocr_) QVERIFY(ppocr_runtime_supported(QDir(QCoreApplication::applicationDirPath()).filePath("models/onnxruntime.dll")));
#endif
    }

    void ppocrRecognizesRenderedText() {
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        auto &ocr = OCRManager::instance();
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        QCOMPARE(get_current_engine(), std::optional<QString>(OCRManager::ENGINE_PP_RUST));
        QVERIFY(ocr.is_engine_loaded());
        QVERIFY(get_ocr_memory_status().contains("ppocr_rust"));
        // Loading again reuses the engine.
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        const auto result = recognize_text(text_image("Hello 2026"));
        QCOMPARE(result.code, 100);
        QVERIFY2(recognized_text(result).contains("Hello"), qPrintable(recognized_text(result)));
        QVERIFY(result.elapse > 0);
        QCOMPARE(result.data.first().box.size(), 4);
        // One position per character, in reading order and inside the line.
        for (const auto &line : result.data) {
            QCOMPARE(line.chars.size(), line.text.toUcs4().size());
            float previous = 0;
            for (const auto &span : line.chars) {
                QVERIFY2(span.start >= previous - 1e-6f && span.start <= span.center && span.center <= span.end && span.end <= 1.0f, qPrintable(line.text));
                previous = span.end;
            }
        }
        QVERIFY(format_ocr_result_text(result).contains("2026"));
        // Formats other than RGB888 are converted; blank and null images find nothing.
        QImage alpha = text_image("Second line").convertToFormat(QImage::Format_ARGB32);
        QVERIFY(recognized_text(recognize_text(alpha)).contains("Second"));
        QImage white(200, 80, QImage::Format_RGB32);
        white.fill(Qt::white);
        const auto blank = recognize_text(white);
        QCOMPARE(blank.code, 100);
        QVERIFY(blank.data.isEmpty());
        QVERIFY(recognize_text(QImage()).data.isEmpty());
        // Releasing frees the engine; the next recognition loads it again.
        release_ocr_engine();
        QVERIFY(!ocr.is_engine_loaded());
        QVERIFY(recognized_text(recognize_text(text_image("Again"))).contains("Again"));
        QVERIFY(ocr.is_engine_loaded());
    }

    // A tilted line reads the same as a level one, both ways up to 60 degrees.
    void ppocrRecognizesTiltedText() {
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        for (const int degrees : {-60, -45, -30, -15, 15, 30, 45, 60}) {
            const auto text = recognized_text(recognize_text(text_image("Hello 2026", degrees)));
            QVERIFY2(text == "Hello 2026", qPrintable(QString("%1: %2").arg(degrees).arg(text)));
        }
        // A user's screenshot: Chinese rising at 45 degrees.
        const QImage screenshot(JIETUBA_OCR_FIXTURE_DIR "/ocr_tilted.png");
        QVERIFY(!screenshot.isNull());
        QCOMPARE(recognized_text(recognize_text(screenshot)), QString::fromUtf8("滚滚长江东逝水"));
    }

    // A page of text leaves the process holding about what it held before, page after page, with the
    // models still loaded; while it runs, detection and recognition share one pool sized to need.
    void ppocrHandsItsWorkingMemoryBackAfterEachPage() {
#ifndef Q_OS_WIN
        QSKIP("measures Windows private bytes");
#else
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        const auto committed_mb = [] {
            PROCESS_MEMORY_COUNTERS_EX counters{};
            counters.cb = sizeof(counters);
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters), sizeof(counters));
            return counters.PrivateUsage / 1048576.0;
        };
        // What the first recognition sets up once belongs to the baseline.
        QVERIFY(recognized_text(recognize_text(text_image("Warm up"))).contains("Warm"));
        const double before = committed_mb();
        const QSize size(1600, 800);
        const QImage page = draw_page(size, 14, screen_lines(size, 14));
        for (int attempt = 1; attempt <= 3; ++attempt) {
            std::atomic_bool running = true;
            double peak = before;
            std::thread sampler([&] {
                while (running) {
                    peak = std::max(peak, committed_mb());
                    Sleep(1);
                }
            });
            const auto result = recognize_text(page);
            running = false;
            sampler.join();
            QVERIFY(!result.data.isEmpty());
            const double after = committed_mb();
            const QString report = QString("page %1: %2 MB before, peak %3, after %4").arg(attempt).arg(before, 0, 'f', 0).arg(peak, 0, 'f', 0).arg(after, 0, 'f', 0);
            QVERIFY2(after - before < 48, qPrintable(report));
            QVERIFY2(peak - before < 240, qPrintable(report));
        }
#endif
    }

    // A wait ending while another thread recognizes neither releases the engine under it nor holds
    // up the main thread until the recognition ends; the release follows it.
    void theIdleWaitEndingDuringARecognitionWaitsForIt() {
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        auto &ocr = OCRManager::instance();
        set_ocr_release_when_idle(std::chrono::milliseconds(10));
        const auto restore = qScopeGuard([] { set_ocr_release_when_idle(std::chrono::milliseconds(0)); });
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        const QSize size(1600, 800);
        const QImage page = draw_page(size, 14, screen_lines(size, 14));
        std::atomic_bool done = false;
        OcrResult result;
        std::thread worker([&] {
            result = recognize_text(page);
            done = true;
        });
        // A loaded engine answers without the lock.
        QThread::msleep(100);
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        QElapsedTimer clock;
        clock.start();
        qint64 longest_gap = 0, last = 0;
        while (!done && clock.elapsed() < 60000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            longest_gap = std::max(longest_gap, clock.elapsed() - last);
            last = clock.elapsed();
        }
        worker.join();
        QCOMPARE(result.code, 100);
        QVERIFY(!result.data.isEmpty());
        QVERIFY2(clock.elapsed() > 200, "the recognition ended before the wait could");
        QVERIFY2(longest_gap < 100, qPrintable(QString("main thread held for %1 ms").arg(longest_gap)));
        QTRY_VERIFY(!ocr.is_engine_loaded());
    }

    // Lines crossing the edges between detection tiles, or lying in the strip two tiles share, read
    // back whole. A 4K screen is padded to 3840 x 2176, 8 pixels above, and cut into tiles 960 wide
    // overlapping by 192, with the last one in each direction taking the rest: the overlaps are
    // x = 768..960, 1536..1728, 2304..2496, 3072..3264 and y = 760..952, 1528..1720 on the screen.
    void ppocrReadsLinesAcrossDetectionTiles() {
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        QVector<PlacedText> texts;
        // Baselines 3 below each horizontal edge put 12px glyphs across it; the rows between them lie
        // in the overlap strips. Rows take turns crossing the near edge of each overlap, crossing its
        // far edge, and holding two short words inside it.
        for (int row = 0, baseline = 27; baseline < 2150; ++row, baseline += 32) {
            texts.append({QPointF(20, baseline), QString("Row %1 starts inside a tile").arg(row + 1)});
            for (const int overlap : {768, 1536, 2304, 3072}) {
                if (row % 3 == 0) {
                    texts.append({QPointF(overlap - 64, baseline), QString("Row %1 runs across the edge at %2").arg(row + 1).arg(overlap)});
                } else if (row % 3 == 1) {
                    texts.append({QPointF(overlap + 128, baseline), QString("Row %1 runs across the edge at %2").arg(row + 1).arg(overlap + 192)});
                } else {
                    texts.append({QPointF(overlap + 12, baseline), QString("%1 in %2").arg(row + 1).arg(overlap)});
                    texts.append({QPointF(overlap + 120, baseline), QString("%1 by %2").arg(row + 1).arg(overlap)});
                }
            }
        }
        QSet<QString> drawn;
        for (const auto &placed : texts) drawn.insert(placed.text);
        const auto read = read_lines(recognize_text(draw_page(QSize(3840, 2160), 12, texts)));
        QStringList missing;
        for (const auto &text : drawn - read) missing << text;
        QVERIFY2(read == drawn, qPrintable(QString("%1 of %2 lines read; missing %3").arg((read & drawn).size()).arg(drawn.size()).arg(missing.mid(0, 6).join("; "))));
    }

    // A long capture takes seconds to read; cancelling stops it within a tile or a line, with nothing
    // recognized, and one cancelled before it starts does no work. The worker threads of the result
    // window, pins and translation pass their cancel on.
    void ppocrStopsSoonAfterCancelling() {
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        const QImage capture = draw_page(QSize(1080, 4500), 16, long_capture_lines());
        // Soon is a part of what the whole capture takes, as a busy machine is slow at both, and the quickest of a
        // few attempts counts, as it may hold up any one of them.
        QElapsedTimer clock;
        clock.start();
        QVERIFY(!recognize_text(capture).data.isEmpty());
        const qint64 soon_ms = clock.elapsed() / 3;
        const auto quickest = [soon_ms](const std::function<qint64()> &attempt) {
            qint64 best = attempt();
            for (int i = 0; i < 3 && best >= soon_ms; ++i) best = std::min(best, attempt());
            return best;
        };
        // Milliseconds from cancelling a running thread to its end; the thread has ended on return.
        const auto stopping_time = [](QThread &thread, const std::function<void()> &cancel) {
            if (!thread.isRunning()) thread.start();
            QThread::msleep(300);
            cancel();
            QElapsedTimer since;
            since.start();
            thread.wait();
            return since.elapsed();
        };
        const auto late = [soon_ms](qint64 ms) { return QString("%1 ms, soon is %2 ms").arg(ms).arg(soon_ms); };
        bool nothing_read = true, reported = false;

        const qint64 before_start_ms = quickest([&] {
            const std::atomic_bool cancelled = true;
            clock.restart();
            nothing_read &= recognize_text(capture, &cancelled).data.isEmpty();
            return clock.elapsed();
        });
        QVERIFY2(before_start_ms < soon_ms, qPrintable(late(before_start_ms)));
        const qint64 reading_ms = quickest([&] {
            std::atomic_bool cancelled = false;
            std::unique_ptr<QThread> reading(QThread::create([&] { nothing_read &= recognize_text(capture, &cancelled).data.isEmpty(); }));
            return stopping_time(*reading, [&] { cancelled = true; });
        });
        QVERIFY2(reading_ms < soon_ms, qPrintable(late(reading_ms)));
        QObject context;
        const qint64 window_ms = quickest([&] {
            auto *recognition = recognize_async(capture, &context, [&](const QVector<OcrTextLine> &, const QString &, const text_table::Table &, const OcrResult &) { reported = true; });
            return stopping_time(*recognition, [&] { recognition->cancel(); });
        });
        QVERIFY2(window_ms < soon_ms, qPrintable(late(window_ms)));
        const qint64 pin_ms = quickest([&] {
            PinOcrThread pin(capture, QTransform());
            const qint64 ms = stopping_time(pin, [&] { pin.cancel(); });
            nothing_read &= pin.result && pin.result->data.isEmpty();
            return ms;
        });
        QVERIFY2(pin_ms < soon_ms, qPrintable(late(pin_ms)));
        const qint64 translation_ms = quickest([&] {
            TranslationOcrThread translation(capture);
            return stopping_time(translation, [&] { translation.cancel(); });
        });
        QVERIFY2(translation_ms < soon_ms, qPrintable(late(translation_ms)));
        QCoreApplication::processEvents();
        QVERIFY(nothing_read);
        QVERIFY(!reported);
    }

    // The engine follows the chosen model and reloads when it changes; Auto takes the catalog's
    // choice, not the saved model. A deleted model gives way to the automatic choice while the
    // setting stays as it was.
    void switchingModelsReloadsAndAMissingOneFallsBackToAuto() {
        if (!ppocr_) QSKIP("PP-OCR pack is not installed; set JIETUBA_PPOCR_MODELS.");
        set_oneocr_available_for_test(false);
        const auto restore = qScopeGuard([] {
            set_oneocr_available_for_test(std::nullopt);
            set_ppocr_model({});
            set_ocr_engine(OCRManager::ENGINE_AUTO);
        });
        // A chosen Snipping Tool OCR that is not there gives way to PP-OCR.
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_ONEOCR));
        QCOMPARE(get_current_engine(), std::optional<QString>(OCRManager::ENGINE_PP_RUST));
        const QDir root(ppocr_models::models_root());
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        ppocr_models::import_model("copy", root.filePath("PP-OCRv6_det_small.onnx"), root.filePath("PP-OCRv6_rec_small.onnx"));
        set_ppocr_model("copy");
        QCOMPARE(OCRManager::instance().selected_ppocr_model()->value("id").toString(), QString("copy"));
        QVERIFY(recognized_text(recognize_text(text_image("Switched"))).contains("Switched"));
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_AUTO));
        QCOMPARE(OCRManager::instance().selected_ppocr_model()->value("id").toString(), QString());
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        release_ocr_engine();
        ppocr_models::remove("copy");
        QCOMPARE(get_ppocr_status(), QString("available"));
        QCOMPARE(OCRManager::instance().selected_ppocr_model()->value("id").toString(), QString());
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        QVERIFY(recognized_text(recognize_text(text_image("Fallback"))).contains("Fallback"));
    }

    // Failures carry the reason the result window explains: no model at all, or a model that
    // does not load with nothing else to use.
    void failuresReportTheirReason() {
        set_oneocr_available_for_test(false);
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const auto restore = qScopeGuard([] {
            release_ocr_engine();
            ppocr_models::set_models_root_for_test({});
            set_oneocr_available_for_test(std::nullopt);
            set_ppocr_model({});
            set_ocr_engine(OCRManager::ENGINE_AUTO);
        });
        QVERIFY(!set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        auto result = recognize_text(text_image("x"));
        QCOMPARE(result.code, -1);
        QCOMPARE(result.reason, QString("no_model"));
        // A model without the runtime points at the runtime, not at another model.
        write_placeholder_model(models.path());
        QVERIFY(!set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        result = recognize_text(text_image("x"));
        QCOMPARE(result.code, -1);
        QCOMPARE(result.reason, QString("no_runtime"));
        QVERIFY(QDir(QDir(models.path()).filePath("placeholder")).removeRecursively());
        if (!ppocr_) return;
        const QDir pack(QDir(QCoreApplication::applicationDirPath()).filePath("models"));
        QVERIFY(QFile::copy(pack.filePath("onnxruntime.dll"), QDir(models.path()).filePath("onnxruntime.dll")));
        const auto model = ppocr_models::import_model("only", pack.filePath("PP-OCRv6_det_small.onnx"), pack.filePath("PP-OCRv6_rec_small.onnx"));
        QFile det(model.value("det").toString());
        QVERIFY(det.open(QIODevice::WriteOnly | QIODevice::Truncate));
        det.write("not a model");
        det.close();
        set_ppocr_model("only");
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        result = recognize_text(text_image("x"));
        QCOMPARE(result.code, -1);
        QCOMPARE(result.reason, QString("model_broken"));
    }

    // Switching engines closes the one no longer chosen.
    void switchingEnginesReleasesTheOldOne() {
        if (!ppocr_ || !get_available_engines().contains(OCRManager::ENGINE_ONEOCR)) QSKIP("needs both engines");
        auto &ocr = OCRManager::instance();
        QVERIFY(initialize_ocr(OCRManager::ENGINE_PP_RUST));
        QVERIFY(ocr.is_engine_loaded());
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_ONEOCR));
        QVERIFY(!ocr.is_engine_loaded());
        QVERIFY(initialize_ocr());
        QVERIFY(get_ocr_memory_status().contains(QString::fromUtf8("截图工具")));
        QVERIFY(recognized_text(recognize_text(text_image("Snipping"))).contains("Snipping"));
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_PP_RUST));
        QVERIFY(!ocr.is_engine_loaded());
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_AUTO));
    }

    // A Store update moves the package: the load from the old directory fails, the lookup runs
    // again at once and the load is retried with the new one. Removed, it falls out of the list.
    void aMovedSnippingToolIsFoundAgainAndARemovedOneDropsOut() {
#ifndef Q_OS_WIN
        QSKIP("the Snipping Tool engine is a Windows component");
#else
        QTemporaryDir packages;
        QVERIFY(packages.isValid());
        SnippingToolPackage installed = fake_package(packages, "old");
        QVERIFY(installed);
        int lookups = 0;
        set_snipping_tool_finder_for_test([&] { ++lookups; return installed; }, std::chrono::hours(1));
        const auto restore = qScopeGuard([] {
            set_snipping_tool_finder_for_test({});
            set_ocr_engine(OCRManager::ENGINE_AUTO);
        });
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_ONEOCR));
        QCOMPARE(lookups, 1);
        QVERIFY(QDir(installed->second).removeRecursively());
        installed = fake_package(packages, "new");
        QVERIFY(installed);
        QVERIFY(initialize_ocr(OCRManager::ENGINE_ONEOCR));
        QCOMPARE(lookups, 2);
        QVERIFY(get_ocr_memory_status().contains(QString::fromUtf8("截图工具")));

        // Removed before the engine was loaded again: the load fails and the engine is no longer listed.
        release_ocr_engine();
        set_snipping_tool_finder_for_test([&] { ++lookups; return installed; }, std::chrono::hours(1));
        installed = fake_package(packages, "gone");
        QVERIFY(installed);
        lookups = 0;
        QVERIFY(get_available_engines().contains(OCRManager::ENGINE_ONEOCR));
        QVERIFY(QDir(installed->second).removeRecursively());
        installed.reset();
        QVERIFY(!initialize_ocr(OCRManager::ENGINE_ONEOCR));
        QCOMPARE(lookups, 2);
        QVERIFY(!get_available_engines().contains(OCRManager::ENGINE_ONEOCR));
        set_ocr_engine(OCRManager::ENGINE_ONEOCR);
        QVERIFY(get_current_engine() != OCRManager::ENGINE_ONEOCR);

        // Removed while chosen: the recognition that finds it gone is done by PP-OCR instead.
        if (!ppocr_) return;
        installed = fake_package(packages, "gone-while-chosen");
        QVERIFY(installed);
        set_snipping_tool_finder_for_test([&] { return installed; }, std::chrono::hours(1));
        QVERIFY(set_ocr_engine(OCRManager::ENGINE_ONEOCR));
        QCOMPARE(get_current_engine(), std::optional<QString>(OCRManager::ENGINE_ONEOCR));
        QVERIFY(QDir(installed->second).removeRecursively());
        installed.reset();
        QVERIFY(recognized_text(recognize_text(text_image("Snipping"))).contains("Snipping"));
        QCOMPARE(get_current_engine(), std::optional<QString>(OCRManager::ENGINE_PP_RUST));
#endif
    }
};

QTEST_MAIN(OcrManagerTests)
#include "test_ocr_manager.moc"
