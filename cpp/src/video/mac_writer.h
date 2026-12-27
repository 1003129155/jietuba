#pragma once
#include <QSize>
#include <cstdint>
#include <span>
#include <string>
#import <AVFoundation/AVFoundation.h>

// For Objective-C++ sources only.
namespace jietuba::video {
NSDictionary *encoder_specification(bool hardware);

// The new file at the output path, removed again unless it is kept.
class OutputFile {
public:
    // Throws WorkerError.
    explicit OutputFile(const std::string &path);
    ~OutputFile() {
        if (!kept_) remove();
    }
    OutputFile(const OutputFile &) = delete;
    OutputFile &operator=(const OutputFile &) = delete;
    void remove() const;
    void keep() { kept_ = true; }
private:
    const std::string path_;
    bool kept_ = false;
};

struct MacWriterOptions {
    std::string output;
    QSize size;
    int fps = 30;
    int bitrate = 4000000;
    bool sound = true;
    bool hardware = true;
    // What is written comes in as it happens, and whatever the encoder has no time for is lost.
    bool live = true;
};

// Writes an MP4 file. The times count from the start of the video; every failure is a WorkerError.
class MacWriter {
public:
    static constexpr int SOUND_RATE = 48000;
    explicit MacWriter(const MacWriterOptions &options);
    ~MacWriter();
    MacWriter(const MacWriter &) = delete;
    MacWriter &operator=(const MacWriter &) = delete;

    // Throws once the writing has failed.
    void throw_if_failed() const;
    // False while the encoder is still busy with earlier pictures.
    bool takes_picture() const;
    // Only when it takes one.
    void add_picture(CVPixelBufferRef picture, CMTime at);
    // None is to come any more; the sound would wait for it otherwise. The same goes for end_sound().
    void end_pictures();
    // False without a sound track, or while the encoder is still busy with earlier sound.
    bool takes_sound() const;
    // Only when it takes some: interleaved stereo that starts at a frame of the track. A failure shows in the next throw_if_failed().
    void add_sound(std::span<const int16_t> samples, int64_t start);
    void end_sound();
    // The last picture lasts until the end. Nothing may be added from now on.
    void finish(CMTime end);
private:
    AVAssetWriter *writer_ = nil;
    AVAssetWriterInput *pictures_ = nil, *sound_ = nil;
    AVAssetWriterInputPixelBufferAdaptor *adaptor_ = nil;
    CMAudioFormatDescriptionRef sound_format_ = nullptr;
    bool pictures_ended_ = false, sound_ended_ = false;
};
}
