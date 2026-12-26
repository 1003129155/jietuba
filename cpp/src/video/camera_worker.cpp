#include "video/camera_worker.h"
#include "core/shared_memory.h"
#include "video/worker_pipe.h"
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSharedMemory>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <thread>
#include <tuple>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
#else
#include "capture/mac_camera.h"
#include <unistd.h>
#endif

namespace jietuba::video {
std::vector<int> camera_modes_by_preference(const std::vector<CameraMode> &modes) {
    const auto rank = [](const CameraMode &mode) {
        constexpr double SMOOTH = 23.9;
        const double missing = double(1280 * 720) - double(mode.width) * mode.height;
        // A picture that is too small shows more than one that is too large costs.
        return std::make_tuple(std::max(SMOOTH - mode.fps, 0.0), missing > 0 ? 2 * missing : -missing, mode.compression, std::abs(mode.fps - 30));
    };
    std::vector<int> order(modes.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return rank(modes[size_t(a)]) < rank(modes[size_t(b)]); });
    return order;
}

namespace {
#ifdef Q_OS_WIN
constexpr auto STREAM = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

const char *error_code(HRESULT result) {
    switch (result) {
    case E_ACCESSDENIED: return "camera_denied";
    case MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED:
    case MF_E_SHUTDOWN:
    case HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND):
    case HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED):
    case HRESULT_FROM_WIN32(ERROR_GEN_FAILURE): return "camera_missing";
    // Another program holds it: a camera may open and only fail as the first picture is asked for.
    case MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED:
    case MF_E_HW_MFT_FAILED_START_STREAMING:
    case HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION):
    case HRESULT_FROM_WIN32(ERROR_BUSY): return "camera_busy";
    default: return "camera";
    }
}

void check(HRESULT result, const char *step) {
    if (SUCCEEDED(result)) return;
    char text[96] = {};
    snprintf(text, sizeof text, "%s: 0x%08lx", step, static_cast<unsigned long>(result));
    throw WorkerError(error_code(result), text);
}

struct MediaFoundation {
    MediaFoundation() {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
        check(MFStartup(MF_VERSION, MFSTARTUP_LITE), "MFStartup");
    }
};

// One camera, read picture by picture as RGB32.
class CameraReader {
public:
    explicit CameraReader(const QString &source) {
        ComPtr<IMFAttributes> options;
        check(MFCreateAttributes(&options, 1), "MFCreateAttributes");
        // Converts and decodes whatever the camera delivers.
        check(options->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE), "ENABLE_VIDEO_PROCESSING");
        const auto name = source.toStdWString();
        if (source.startsWith(R"(\\?\)")) {
            ComPtr<IMFAttributes> device;
            check(MFCreateAttributes(&device, 2), "MFCreateAttributes");
            check(device->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID), "SOURCE_TYPE");
            check(device->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, name.c_str()), "SYMBOLIC_LINK");
            check(MFCreateDeviceSource(device.Get(), &camera_), "MFCreateDeviceSource");
            check(MFCreateSourceReaderFromMediaSource(camera_.Get(), options.Get(), &reader_), "MFCreateSourceReaderFromMediaSource");
        } else {
            check(MFCreateSourceReaderFromURL(name.c_str(), options.Get(), &reader_), "MFCreateSourceReaderFromURL");
        }
        choose_mode();
        note_format();
    }
    // Without it the camera's light may stay on.
    ~CameraReader() {
        if (camera_) camera_->Shutdown();
    }

    QImage read() {
        for (;;) {
            DWORD flags = 0;
            ComPtr<IMFSample> sample;
            check(reader_->ReadSample(STREAM, 0, nullptr, &flags, nullptr, &sample), "ReadSample");
            if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) throw WorkerError("camera_missing", "The camera stopped");
            if (flags & MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED) set_output();
            if (flags & (MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) note_format();
            if (sample) return picture(sample.Get());
        }
    }
private:
    void choose_mode() {
        std::vector<ComPtr<IMFMediaType>> types;
        std::vector<CameraMode> modes;
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> type;
            const HRESULT found = reader_->GetNativeMediaType(STREAM, i, &type);
            if (found == MF_E_NO_MORE_TYPES) break;
            check(found, "GetNativeMediaType");
            UINT32 width = 0, height = 0, frames = 0, seconds = 0;
            GUID subtype{};
            if (FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height)) || FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype))) continue;
            MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &frames, &seconds);
            const bool stream = subtype == MFVideoFormat_H264 || subtype == MFVideoFormat_HEVC || subtype == MFVideoFormat_H264_ES;
            modes.push_back({static_cast<int>(width), static_cast<int>(height), seconds ? double(frames) / seconds : 0,
                             stream ? 2 : subtype == MFVideoFormat_MJPG ? 1 : 0});
            types.push_back(type);
        }
        HRESULT result = MF_E_INVALIDMEDIATYPE;
        for (const int index : camera_modes_by_preference(modes)) {
            result = reader_->SetCurrentMediaType(STREAM, nullptr, types[size_t(index)].Get());
            if (SUCCEEDED(result)) result = try_output();
            if (SUCCEEDED(result)) return;
        }
        check(result, "SetCurrentMediaType");
    }

    HRESULT try_output() {
        ComPtr<IMFMediaType> type;
        HRESULT result = MFCreateMediaType(&type);
        if (SUCCEEDED(result)) result = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (SUCCEEDED(result)) result = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        return SUCCEEDED(result) ? reader_->SetCurrentMediaType(STREAM, nullptr, type.Get()) : result;
    }
    void set_output() { check(try_output(), "SetCurrentMediaType"); }

    void note_format() {
        ComPtr<IMFMediaType> type;
        check(reader_->GetCurrentMediaType(STREAM, &type), "GetCurrentMediaType");
        UINT32 width = 0, height = 0;
        check(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height), "MF_MT_FRAME_SIZE");
        size_ = QSize(static_cast<int>(width), static_cast<int>(height));
        visible_ = QRect(QPoint(), size_);
        MFVideoArea area{};
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8 *>(&area), sizeof area, nullptr)))
            if (const QRect inner = visible_ & QRect(area.OffsetX.value, area.OffsetY.value, area.Area.cx, area.Area.cy); !inner.isEmpty()) visible_ = inner;
        UINT32 stride = 0;
        LONG line = static_cast<LONG>(width * 4);
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride))) line = static_cast<LONG>(stride);
        else MFGetStrideForBitmapInfoHeader(MFVideoFormat_RGB32.Data1, width, &line);
        stride_ = line;
    }

    // The lines may be padded or stored from the bottom up.
    QImage picture(IMFSample *sample) const {
        ComPtr<IMFMediaBuffer> buffer;
        check(sample->ConvertToContiguousBuffer(&buffer), "ConvertToContiguousBuffer");
        QImage image(size_, QImage::Format_RGB32);
        if (image.isNull()) throw std::bad_alloc();
        const auto copy = [&](const BYTE *first, LONG stride) {
            for (int y = 0; y < size_.height(); ++y) std::memcpy(image.scanLine(y), first + ptrdiff_t(stride) * y, size_t(size_.width()) * 4);
        };
        if (ComPtr<IMF2DBuffer> planar; SUCCEEDED(buffer.As(&planar))) {
            BYTE *first = nullptr;
            LONG stride = 0;
            check(planar->Lock2D(&first, &stride), "Lock2D");
            copy(first, stride);
            planar->Unlock2D();
        } else {
            BYTE *data = nullptr;
            DWORD length = 0;
            check(buffer->Lock(&data, nullptr, &length), "Lock");
            const auto line = static_cast<size_t>(std::abs(stride_));
            const bool complete = line >= size_t(size_.width()) * 4 && length >= line * size_t(size_.height());
            if (complete) copy(stride_ < 0 ? data + line * size_t(size_.height() - 1) : data, stride_);
            buffer->Unlock();
            if (!complete) throw WorkerError("camera", "The camera delivered an incomplete picture");
        }
        return visible_.size() == size_ ? image : image.copy(visible_);
    }

    MediaFoundation media_foundation_;
    ComPtr<IMFMediaSource> camera_;
    ComPtr<IMFSourceReader> reader_;
    QSize size_;
    QRect visible_;
    LONG stride_ = 0;
};

void leave_now() { TerminateProcess(GetCurrentProcess(), 0); }
#else
template <class Body>
auto translated(const Body &body) {
    try {
        return body();
    } catch (const mac::CameraError &error) {
        throw WorkerError(error.code, error.what());
    }
}

class CameraReader {
public:
    explicit CameraReader(const QString &source)
        : reader_(translated([&] {
              return std::make_unique<mac::CameraReader>(source, [](const std::vector<mac::CameraMode> &modes) {
                  std::vector<CameraMode> known;
                  for (const auto &mode : modes) known.push_back({mode.width, mode.height, mode.fps, mode.compression});
                  return camera_modes_by_preference(known);
              });
          })) {}
    QImage read() {
        return translated([this] { return reader_->read(); });
    }
private:
    std::unique_ptr<mac::CameraReader> reader_;
};

void leave_now() { _exit(0); }
#endif

// The middle of the picture in the shape of size.
QImage fitted(const QImage &picture, const QSize &size, bool mirror) {
    QRect middle(QPoint(), size.scaled(picture.size(), Qt::KeepAspectRatio));
    middle.moveCenter(picture.rect().center());
    // Averaging every pixel is only needed, and only cheap enough, for a small result.
    const bool averaged = middle.height() > size.height() * 3 / 2;
    const QImage source = averaged ? picture.copy(middle).scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation) : picture;
    QImage result(size, QImage::Format_RGB32);
    QPainter painter(&result);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    if (mirror) painter.setTransform(QTransform(-1, 0, 0, 1, size.width(), 0));
    painter.drawImage(result.rect(), source, averaged ? source.rect() : middle);
    painter.end();
    // Media Foundation leaves the unused byte 0, which would be see-through in a window with transparency.
    for (int y = 0; y < size.height(); ++y) {
        auto *pixels = reinterpret_cast<QRgb *>(result.scanLine(y));
        for (int x = 0; x < size.width(); ++x) pixels[x] |= 0xff000000;
    }
    return result;
}

struct Request {
    QSize size;
    bool mirror = false;
};

// Holds the newest request until it is taken.
class Requests {
public:
    void put(const Request &request) {
        const std::lock_guard lock(mutex_);
        waiting_ = request;
        changed_.notify_one();
    }
    void end() {
        const std::lock_guard lock(mutex_);
        ended_ = true;
        changed_.notify_one();
    }
    std::optional<Request> take() {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [this] { return ended_ || waiting_; });
        return ended_ ? std::nullopt : std::exchange(waiting_, std::nullopt);
    }
private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<Request> waiting_;
    bool ended_ = false;
};

void show_camera(const QString &source, const QString &memory_key, Pipe input, Pipe output) {
    QSharedMemory memory(shared_memory_key(memory_key));
    if (!memory.attach()) throw WorkerError("camera", ("Shared memory: " + memory.errorString()).toStdString());
    drop_shared_memory_name(memory_key);
    Requests requests;
    const LineReader reader(
        input,
        [&requests](const QByteArray &line) {
            const auto command = QJsonDocument::fromJson(line).object();
            if (command.value("command").toString() == "picture")
                requests.put({QSize(command.value("width").toInt(), command.value("height").toInt()), command.value("mirror").toBool()});
        },
        [&requests] {
            requests.end();
            // A driver that hangs must not keep the camera on.
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                leave_now();
            }).detach();
        });
    CameraReader camera(source);
    while (const auto request = requests.take()) {
        const auto [size, mirror] = *request;
        if (size.isEmpty() || qint64(size.width()) * size.height() * 4 > memory.size()) throw WorkerError("arguments", "The picture does not fit the shared memory");
        const QImage picture = fitted(camera.read(), size, mirror);
        std::memcpy(memory.data(), picture.constBits(), size_t(picture.sizeInBytes()));
        emit_event(output, "picture", QJsonDocument(QJsonObject{{"width", size.width()}, {"height", size.height()}}).toJson(QJsonDocument::Compact));
    }
}
}

int camera_main(const std::vector<std::string> &args) {
    return with_standard_pipes([&args](Pipe input, Pipe output) {
        return report_failure(output, [&] {
            prepare_process();
            if (args.size() != 2) throw WorkerError("arguments", "Expected: <camera> <shared memory>");
            show_camera(QString::fromStdString(args[0]), QString::fromStdString(args[1]), input, output);
        });
    });
}
}
