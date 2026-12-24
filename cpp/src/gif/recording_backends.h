#pragma once
#include "gif/recording_session.h"

// The two recorders as the recording session drives them.
namespace jietuba {
class FrameRecorder;
class VideoRecorder;

// Frames in memory for playback and export, captured in this process.
class GifBackend : public RecordingBackend {
    Q_OBJECT
public:
    // The recorder is the caller's: playback reads its frames.
    explicit GifBackend(FrameRecorder *recorder, QObject *parent = nullptr);
    bool needs_file() const override { return false; }
    void prepare() override;
    std::shared_future<void> release() override;
    void start(const QRect &area, const RecordingSettings &settings, const QString &file) override;
    void pause(bool paused) override;
    void stop() override;
    bool must_finish() const override { return false; }
private:
    void on_stopped();
    FrameRecorder *recorder_;
};

// A video file, written by a process of its own.
class Mp4Backend : public RecordingBackend {
    Q_OBJECT
public:
    explicit Mp4Backend(QObject *parent = nullptr);
    bool needs_file() const override { return true; }
    void start(const QRect &area, const RecordingSettings &settings, const QString &file) override;
    void pause(bool paused) override;
    void stop() override;
    bool must_finish() const override;
private:
    VideoRecorder *recorder_;
};
}
