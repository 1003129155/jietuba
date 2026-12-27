#include "gif/cameras.h"
#ifdef Q_OS_WIN
#include "core/logger.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <wrl/client.h>
#else
#include "capture/mac_camera.h"
#include <QCoreApplication>
#include <QPointer>
#include <QThread>
#endif

namespace jietuba {
#ifdef Q_OS_WIN
namespace {
using Microsoft::WRL::ComPtr;

QString text_of(IMFActivate *device, const GUID &key) {
    wchar_t *text = nullptr;
    UINT32 length = 0;
    if (FAILED(device->GetAllocatedString(key, &text, &length))) return {};
    const auto found = QString::fromWCharArray(text, static_cast<qsizetype>(length));
    CoTaskMemFree(text);
    return found;
}

HRESULT list_cameras(std::vector<Camera> &found) {
    ComPtr<IMFAttributes> wanted;
    HRESULT result = MFCreateAttributes(&wanted, 1);
    if (SUCCEEDED(result)) result = wanted->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    IMFActivate **devices = nullptr;
    UINT32 count = 0;
    if (SUCCEEDED(result)) result = MFEnumDeviceSources(wanted.Get(), &devices, &count);
    if (FAILED(result)) return result;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IMFActivate> device;
        device.Attach(devices[i]);
        const Camera camera{text_of(device.Get(), MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK), text_of(device.Get(), MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)};
        if (!camera.id.isEmpty()) found.push_back(camera);
    }
    CoTaskMemFree(devices);
    return S_OK;
}
}

std::vector<Camera> connected_cameras() {
    // Delay loaded: missing on Windows editions without the Media Feature Pack.
    for (const wchar_t *dll : {L"mfplat.dll", L"mf.dll"})
        if (!LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) return {};
    std::vector<Camera> found;
    HRESULT result = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (SUCCEEDED(result)) {
        result = list_cameras(found);
        MFShutdown();
    }
    if (FAILED(result)) log_warning(T("无法列出摄像头: {error}", {{"error", QString("0x%1").arg(static_cast<quint32>(result), 8, 16, QChar('0'))}}), "Video");
    return found;
}

void ask_for_camera(QObject *, std::function<void()> settled) { settled(); }
#else
std::vector<Camera> connected_cameras() {
    std::vector<Camera> found;
    for (const auto &[id, name] : mac::cameras()) found.push_back({id, name});
    return found;
}

void ask_for_camera(QObject *context, std::function<void()> settled) {
    mac::ask_for_camera([context = QPointer(context), settled = std::move(settled)] {
        if (QThread::isMainThread()) return settled();
        QMetaObject::invokeMethod(qApp, [context, settled] {
            if (context) settled();
        });
    });
}
#endif
}
