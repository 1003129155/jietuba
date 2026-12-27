#include "gif/microphones.h"
#ifdef Q_OS_MACOS
#include "capture/mac_microphone.h"
#endif
#include "core/logger.h"
#include "core/native.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QThreadPool>
#include <utility>

namespace jietuba {
namespace {
void report(const QPointer<QObject> &context, const std::function<void(const QString &, const QString &)> &failed, const QString &code, const QString &message) {
    QMetaObject::invokeMethod(qApp, [context, failed, code, message] {
        log_warning(T("麦克风打不开: {code}: {message}", {{"code", code}, {"message", message}}), "Video");
        if (context) failed(code, message);
    });
}
}

#ifdef Q_OS_WIN
std::vector<Microphone> connected_microphones() {
    char error[512] = {};
    char *text = jb_microphones(error, sizeof error);
    if (!text) {
        log_warning(T("无法列出麦克风: {error}", {{"error", QString::fromUtf8(error)}}), "Video");
        return {};
    }
    const auto list = QJsonDocument::fromJson(text).array();
    jb_microphones_free(text);
    std::vector<Microphone> found;
    for (const auto &item : list) found.push_back({item.toObject().value("id").toString(), item.toObject().value("name").toString()});
    return found;
}

void probe_microphone(const Microphone &microphone, QObject *context, std::function<void(const QString &, const QString &)> failed) {
    QThreadPool::globalInstance()->start([microphone, context = QPointer(context), failed = std::move(failed)] {
        char code[64] = {}, message[1024] = {};
        const QByteArray id = microphone.id == "default" ? QByteArray("") : microphone.id.toUtf8();
        if (jb_microphone_probe(id.constData(), microphone.name.toUtf8().constData(), code, sizeof code, message, sizeof message)) return;
        report(context, failed, code, QString::fromUtf8(message));
    });
}
#elif defined(Q_OS_MACOS)
std::vector<Microphone> connected_microphones() {
    std::vector<Microphone> found;
    try {
        for (const auto &[id, name] : mac::microphones()) found.push_back({QString::fromStdString(id), QString::fromStdString(name)});
    } catch (const mac::MicrophoneError &error) {
        log_warning(T("无法列出麦克风: {error}", {{"error", QString::fromUtf8(error.what())}}), "Video");
    }
    return found;
}

void probe_microphone(const Microphone &microphone, QObject *context, std::function<void(const QString &, const QString &)> failed) {
    // The user may take any time to answer, so no thread waits for it.
    mac::ask_for_microphone([microphone, context = QPointer(context), failed = std::move(failed)] {
        QThreadPool::globalInstance()->start([microphone, context, failed] {
            try {
                const mac::MicrophoneSource opened({microphone.id.toStdString(), microphone.name.toStdString()}, [](const mac::MicrophoneSource::Packet &) {});
            } catch (const mac::MicrophoneError &error) {
                report(context, failed, error.code, QString::fromUtf8(error.what()));
            }
        });
    });
}
#else
std::vector<Microphone> connected_microphones() { return {}; }
void probe_microphone(const Microphone &, QObject *, std::function<void(const QString &, const QString &)>) {}
#endif
}
