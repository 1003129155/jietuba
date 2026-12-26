#pragma once
#include <QString>
#include <functional>
#include <vector>

class QObject;

// The microphones an MP4 can be recorded with. Ids are those of RecordingOptions::microphone.
namespace jietuba {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
constexpr bool MICROPHONE_SUPPORTED = true;
#else
constexpr bool MICROPHONE_SUPPORTED = false;
#endif

struct Microphone {
    QString id;
    QString name;
};

// The connected ones; none when the system cannot list them.
std::vector<Microphone> connected_microphones();

// Opens one and closes it again in the background, which is when the system asks for permission. A failure reaches
// failed on context's thread, unless context is gone by then.
void probe_microphone(const Microphone &microphone, QObject *context, std::function<void(const QString &code, const QString &message)> failed);
}
