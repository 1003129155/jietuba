#include "gif/microphones.h"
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
        QMetaObject::invokeMethod(qApp, [context, failed, code = QString(code), message = QString::fromUtf8(message)] {
            log_warning(T("麦克风打不开: {code}: {message}", {{"code", code}, {"message", message}}), "Video");
            if (context) failed(code, message);
        });
    });
}
#else
std::vector<Microphone> connected_microphones() { return {}; }
void probe_microphone(const Microphone &, QObject *, std::function<void(const QString &, const QString &)>) {}
#endif
}
