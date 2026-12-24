#include "gif/video_surface.h"
#include "core/logger.h"
#include <QGuiApplication>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dcomp.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
#endif

namespace jietuba {
#ifdef Q_OS_WIN
struct VideoSurface::Composition {
    ComPtr<IDCompositionDesktopDevice> compositor;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual2> visual;
};

namespace {
// A copy of another process's handle, for as long as it takes to open the surface.
struct ForeignHandle {
    ForeignHandle(qint64 process_id, quintptr handle) {
        const HANDLE process = OpenProcess(PROCESS_DUP_HANDLE, FALSE, static_cast<DWORD>(process_id));
        if (!process) return;
        DuplicateHandle(process, reinterpret_cast<HANDLE>(handle), GetCurrentProcess(), &value, 0, FALSE, DUPLICATE_SAME_ACCESS);
        CloseHandle(process);
    }
    ~ForeignHandle() {
        if (value) CloseHandle(value);
    }
    HANDLE value = nullptr;
};
}

bool VideoSurface::show_surface(qint64 process_id, quintptr handle, const QSize &size) {
    clear_surface();
    // Without real windows nothing shows, which is no failure.
    if (QGuiApplication::platformName() != QLatin1String("windows")) return true;
    const ForeignHandle surface(process_id, handle);
    auto composition = std::make_unique<Composition>();
    ComPtr<IUnknown> content;
    const auto window = reinterpret_cast<HWND>(winId());
    HRESULT result = surface.value ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    if (SUCCEEDED(result)) result = DCompositionCreateDevice2(nullptr, IID_PPV_ARGS(&composition->compositor));
    if (SUCCEEDED(result)) result = composition->compositor->CreateTargetForHwnd(window, TRUE, &composition->target);
    if (SUCCEEDED(result)) result = composition->compositor->CreateVisual(&composition->visual);
    if (SUCCEEDED(result)) result = composition->compositor->CreateSurfaceFromHandle(surface.value, &content);
    if (SUCCEEDED(result)) result = composition->visual->SetContent(content.Get());
    if (SUCCEEDED(result)) result = composition->visual->SetBitmapInterpolationMode(DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR);
    if (SUCCEEDED(result)) result = composition->target->SetRoot(composition->visual.Get());
    if (FAILED(result)) {
        log_warning(QString("Video surface: 0x%1").arg(static_cast<quint32>(result), 8, 16, QChar('0')), "GIF");
        return false;
    }
    composition_ = std::move(composition);
    size_ = size;
    fit();
    return true;
}

void VideoSurface::fit() {
    if (!composition_ || size_.isEmpty()) return;
    const auto shown = QSizeF(this->size()) * devicePixelRatioF();
    const D2D_MATRIX_3X2_F scale{{{static_cast<float>(shown.width() / size_.width()), 0, 0, static_cast<float>(shown.height() / size_.height()), 0, 0}}};
    composition_->visual->SetTransform(scale);
    composition_->compositor->Commit();
}
#else
struct VideoSurface::Composition {};
bool VideoSurface::show_surface(qint64, quintptr, const QSize &) { return false; }
void VideoSurface::fit() {}
#endif

VideoSurface::VideoSurface(QWidget *parent) : QWidget(parent) {
    setAttribute(Qt::WA_NativeWindow);
    setAttribute(Qt::WA_DontCreateNativeAncestors);
}

VideoSurface::~VideoSurface() = default;

void VideoSurface::clear_surface() { composition_.reset(); }

void VideoSurface::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    fit();
}
}
