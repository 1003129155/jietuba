#include "core/platform_utils.h"
#include <QDir>
#include <QFile>
#include <QCoreApplication>
#include <QDialog>
#include "core/constants.h"
#include "core/crash_handler.h"
#include "core/logger.h"
#include "core/package_identity.h"
#include <QFileInfo>
#include <QGuiApplication>
#include <QOperatingSystemVersion>
#include <QTimer>
#include <QWidget>
#include <QWindow>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shobjidl.h>
#include <winver.h>
#else
#include "core/mac_front_app.h"
#include "core/mac_system.h"
#include "core/mac_windows.h"
#include <libproc.h>
#include <signal.h>
#endif

namespace jietuba {
namespace {
QTimer *trim_timer = nullptr;
std::function<bool()> trim_busy;
std::function<void()> trim_override;
std::function<bool(const QStringList &, const QString &)> copy_override;

void trim_when_idle() {
    if (trim_busy && trim_busy()) {
        trim_timer->start();
        return;
    }
    // Emptying the working set takes longer as it grows (tens of ms at a few hundred MB),
    // so it runs on a worker thread and the UI thread does not wait for it.
    std::thread([trim = trim_override ? trim_override : std::function<void()>(&trim_working_set)] {
#ifdef Q_OS_WIN
        SetThreadDescription(GetCurrentThread(), L"TrimWorkingSet");
#endif
        run_thread_guarded("TrimWorkingSet", trim);
    }).detach();
}

#ifdef Q_OS_WIN
HWND to_hwnd(quintptr hwnd) { return reinterpret_cast<HWND>(hwnd); }

QString win32_error(DWORD code) { return QString("[WinError %1]").arg(code); }
#endif
}

void trim_working_set() {
#ifdef Q_OS_WIN
    if (!SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1)))
        log_exception(win32_error(GetLastError()), T("释放工作集"));
#endif
}

void set_trim_busy_check(std::function<bool()> predicate) { trim_busy = std::move(predicate); }

void set_trim_for_test(std::function<void()> trim) { trim_override = std::move(trim); }

namespace {
#ifdef Q_OS_WIN
bool shell_copy(const QStringList &sources, const QString &folder) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOperation *operation = nullptr;
    IShellItem *destination = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
    if (SUCCEEDED(hr)) hr = operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_RENAMEONCOLLISION | FOF_NOCONFIRMMKDIR);
    if (SUCCEEDED(hr))
        hr = SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(folder).utf16()), nullptr, IID_PPV_ARGS(&destination));
    for (const QString &source : sources) {
        if (FAILED(hr)) break;
        IShellItem *item = nullptr;
        hr = SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(source).utf16()), nullptr, IID_PPV_ARGS(&item));
        if (SUCCEEDED(hr)) hr = operation->CopyItem(item, destination, nullptr, nullptr);
        if (item) item->Release();
    }
    BOOL aborted = FALSE;
    if (SUCCEEDED(hr)) hr = operation->PerformOperations();
    if (SUCCEEDED(hr)) operation->GetAnyOperationsAborted(&aborted);
    if (destination) destination->Release();
    if (operation) operation->Release();
    if (SUCCEEDED(init)) CoUninitialize();
    if (FAILED(hr)) log_exception(QString("IFileOperation failed: 0x%1").arg(static_cast<quint32>(hr), 8, 16, QChar('0')), T("复制到文件夹"));
    return SUCCEEDED(hr) && !aborted;
}
#endif
}

void copy_into_folder(const QStringList &sources, const QString &folder, std::function<void(bool, const QStringList &)> done) {
    std::function<bool(const QStringList &, const QString &)> copy = copy_override;
#ifdef Q_OS_WIN
    if (!copy) copy = &shell_copy;
#else
    if (!copy) copy = &mac::copy_into_folder;
#endif
    // Held by pointer: a std::function moved from may still hold its target.
    auto handed = done ? std::make_shared<std::function<void(bool, const QStringList &)>>(std::move(done)) : nullptr;
    std::thread([sources, folder, copy = std::move(copy), handed = std::move(handed)]() mutable {
#ifdef Q_OS_WIN
        SetThreadDescription(GetCurrentThread(), L"CopyIntoFolder");
#endif
        QStringList present, missing;
        for (const QString &source : sources) (QFileInfo::exists(source) ? present : missing).append(source);
        bool ok = present.isEmpty();
        if (!present.isEmpty()) run_thread_guarded("CopyIntoFolder", [&] { ok = copy && copy(present, folder); });
        // done goes to the main thread whole, so what it holds is released there.
        if (handed && QCoreApplication::instance())
            QMetaObject::invokeMethod(QCoreApplication::instance(), [handed = std::move(handed), ok, missing] { (*handed)(ok, missing); }, Qt::QueuedConnection);
    }).detach();
}

void set_copy_into_folder_for_test(std::function<bool(const QStringList &, const QString &)> copy) { copy_override = std::move(copy); }

void request_trim_working_set(int delay_ms) {
    if (!trim_timer) {
        trim_timer = new QTimer;
        trim_timer->setSingleShot(true);
        QObject::connect(trim_timer, &QTimer::timeout, &trim_when_idle);
    }
    trim_timer->start(delay_ms);
}

void set_dpi_awareness() {
#ifdef Q_OS_WIN
    const HRESULT hr = SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE);
    if (FAILED(hr)) {
        log_exception(QString("HRESULT 0x%1").arg(static_cast<quint32>(hr), 8, 16, QChar('0')), "SetProcessDpiAwareness");
        if (!SetProcessDPIAware()) log_exception(win32_error(GetLastError()), "SetProcessDPIAware");
    }
#endif
}

double get_system_dpi(double fallback) {
    if (!std::isfinite(fallback) || fallback <= 0) fallback = 96.0;
#ifdef Q_OS_WIN
    // GetDpiForSystem exists from Windows 10 1607; older systems use the device context.
    using GetDpiForSystemFn = UINT(WINAPI *)();
    if (auto *user32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"))) {
            const UINT dpi = fn();
            if (dpi > 0) return static_cast<double>(dpi);
        }
    }
    if (HDC dc = GetDC(nullptr)) {
        const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(nullptr, dc);
        if (dpi > 0) return static_cast<double>(dpi);
    }
#endif
    return fallback;
}

void set_app_user_model_id(const QString &app_id) {
#ifdef Q_OS_WIN
    const HRESULT hr = SetCurrentProcessExplicitAppUserModelID(reinterpret_cast<PCWSTR>(app_id.utf16()));
    if (FAILED(hr)) log_exception(QString("HRESULT 0x%1").arg(static_cast<quint32>(hr), 8, 16, QChar('0')), "SetAppUserModelID");
#else
    Q_UNUSED(app_id);
#endif
}

#ifdef Q_OS_WIN
namespace {
// PKEY_AppUserModel_ID, spelled out so no property-key library has to be linked.
const PROPERTYKEY APP_ID_KEY = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};

struct ComScope {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~ComScope() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

template <typename T> void release(T *&com) {
    if (com) com->Release();
    com = nullptr;
}

// A shortcut's target and AppUserModelID.
std::pair<QString, QString> read_shortcut(const QString &path) {
    ComScope com;
    IShellLinkW *link = nullptr;
    IPersistFile *file = nullptr;
    IPropertyStore *store = nullptr;
    QString target, app_id;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file))) &&
        SUCCEEDED(file->Load(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), STGM_READ))) {
        wchar_t buffer[MAX_PATH * 2] = {};
        if (SUCCEEDED(link->GetPath(buffer, MAX_PATH * 2, nullptr, SLGP_RAWPATH))) target = QString::fromWCharArray(buffer);
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&store)))) {
            PROPVARIANT value;
            PropVariantInit(&value);
            if (SUCCEEDED(store->GetValue(APP_ID_KEY, &value)) && value.vt == VT_LPWSTR && value.pwszVal) app_id = QString::fromWCharArray(value.pwszVal);
            PropVariantClear(&value);
        }
    }
    release(store);
    release(file);
    release(link);
    return {target, app_id};
}

bool write_shortcut(const QString &path, const QString &program, const QString &app_id) {
    ComScope com;
    IShellLinkW *link = nullptr;
    IPersistFile *file = nullptr;
    IPropertyStore *store = nullptr;
    const QString native = QDir::toNativeSeparators(program);
    const QString directory = QDir::toNativeSeparators(QFileInfo(program).absolutePath());
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
    if (SUCCEEDED(hr)) {
        link->SetPath(reinterpret_cast<LPCWSTR>(native.utf16()));
        link->SetWorkingDirectory(reinterpret_cast<LPCWSTR>(directory.utf16()));
        link->SetIconLocation(reinterpret_cast<LPCWSTR>(native.utf16()), 0);
        hr = link->QueryInterface(IID_PPV_ARGS(&store));
    }
    if (SUCCEEDED(hr)) {
        PROPVARIANT value;
        PropVariantInit(&value);
        value.vt = VT_LPWSTR;
        const qsizetype bytes = (app_id.size() + 1) * qsizetype(sizeof(wchar_t));
        value.pwszVal = static_cast<LPWSTR>(CoTaskMemAlloc(static_cast<SIZE_T>(bytes)));
        hr = value.pwszVal ? S_OK : E_OUTOFMEMORY;
        if (SUCCEEDED(hr)) {
            memcpy(value.pwszVal, app_id.utf16(), static_cast<size_t>(bytes));
            hr = store->SetValue(APP_ID_KEY, value);
        }
        PropVariantClear(&value);
        if (SUCCEEDED(hr)) hr = store->Commit();
    }
    if (SUCCEEDED(hr)) hr = link->QueryInterface(IID_PPV_ARGS(&file));
    if (SUCCEEDED(hr)) hr = file->Save(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), TRUE);
    release(store);
    release(file);
    release(link);
    return SUCCEEDED(hr);
}
}

QString shortcut_app_id(const QString &path) { return read_shortcut(path).second; }

void ensure_start_menu_shortcut(const QString &folder, const QString &name, const QStringList &other_names, const QString &program, const QString &app_id) {
    if (folder.isEmpty() || name.isEmpty()) return;
    const QString path = QDir(folder).filePath(name + ".lnk");
    for (const QString &other : other_names) {
        const QString old = QDir(folder).filePath(other + ".lnk");
        if (old.compare(path, Qt::CaseInsensitive) != 0 && QFileInfo::exists(old) && read_shortcut(old).second == app_id) QFile::remove(old);
    }
    if (QFileInfo::exists(path)) {
        const auto [target, id] = read_shortcut(path);
        if (id != app_id) return;
        if (QDir::toNativeSeparators(target).compare(QDir::toNativeSeparators(program), Qt::CaseInsensitive) == 0) return;
    }
    QDir().mkpath(folder);
    if (!write_shortcut(path, program, app_id)) log_warning(T("无法创建开始菜单快捷方式: {path}", {{"path", QDir::toNativeSeparators(path)}}), "Platform");
}

bool show_one_line_tray_message(const QString &text, int timeout_ms) {
    // Qt's tray icon window and its icon ID 0 (QWindowsSystemTrayIcon); the application has one tray icon.
    const wchar_t *const window_name = L"QTrayIconMessageWindow";
    HWND hwnd = nullptr;
    for (HWND window = FindWindowExW(nullptr, nullptr, nullptr, window_name); window; window = FindWindowExW(nullptr, window, nullptr, window_name)) {
        DWORD owner = 0;
        GetWindowThreadProcessId(window, &owner);
        if (owner == GetCurrentProcessId()) {
            hwnd = window;
            break;
        }
    }
    if (!hwnd) return false;
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd;
    data.uID = 0;
    data.uFlags = NIF_INFO | NIF_SHOWTIP;
    data.dwInfoFlags = NIIF_NONE;
    data.uTimeout = static_cast<UINT>(timeout_ms);
    const int length = text.left(255).toWCharArray(data.szInfo);
    data.szInfo[length] = 0;
    return Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
}
#else
QString shortcut_app_id(const QString &) { return {}; }

void ensure_start_menu_shortcut(const QString &, const QString &, const QStringList &, const QString &, const QString &) {}

bool show_one_line_tray_message(const QString &, int) { return false; }
#endif

std::optional<std::pair<quint64, QString>> get_process_identity(qint64 pid) {
    if (pid <= 0) return std::nullopt;
#ifdef Q_OS_WIN
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!handle) return std::nullopt;
    std::optional<std::pair<quint64, QString>> result;
    FILETIME creation{}, exit_time{}, kernel_time{}, user_time{};
    if (GetProcessTimes(handle, &creation, &exit_time, &kernel_time, &user_time)) {
        const quint64 create_time = (static_cast<quint64>(creation.dwHighDateTime) << 32) | creation.dwLowDateTime;
        std::wstring buffer(32768, L'\0');
        DWORD size = static_cast<DWORD>(buffer.size());
        QString image_name;
        if (QueryFullProcessImageNameW(handle, 0, buffer.data(), &size))
            image_name = QFileInfo(QString::fromWCharArray(buffer.data(), static_cast<int>(size))).fileName();
        result = std::make_pair(create_time, image_name);
    }
    CloseHandle(handle);
    return result;
#else
    proc_bsdinfo info{};
    if (proc_pidinfo(static_cast<int>(pid), PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != static_cast<int>(sizeof(info))) return std::nullopt;
    const quint64 create_time = info.pbi_start_tvsec * 1000000 + info.pbi_start_tvusec;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    const int length = proc_pidpath(static_cast<int>(pid), path, sizeof(path));
    return std::make_pair(create_time, length > 0 ? QFileInfo(QFile::decodeName(QByteArray(path, length))).fileName() : QString());
#endif
}

bool terminate_process_by_pid(qint64 pid) {
#ifdef Q_OS_WIN
    HANDLE handle = OpenProcess(PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!handle) return false;
    const bool ok = TerminateProcess(handle, 0) != FALSE;
    CloseHandle(handle);
    return ok;
#else
    // Zero and negative numbers address process groups.
    return pid > 0 && kill(static_cast<pid_t>(pid), SIGKILL) == 0;
#endif
}

QStringList recognized_game_executables(const QString &children_key) {
    QStringList paths;
#ifdef Q_OS_WIN
    HKEY children = nullptr;
    const std::wstring key = children_key.isEmpty() ? std::wstring(L"System\\GameConfigStore\\Children") : children_key.toStdWString();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &children) != ERROR_SUCCESS) return paths;
    std::wstring path(32768, L'\0');
    for (DWORD index = 0;; ++index) {
        wchar_t name[256];
        DWORD name_size = static_cast<DWORD>(std::size(name));
        const LONG status = RegEnumKeyExW(children, index, name, &name_size, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) continue;
        DWORD bytes = static_cast<DWORD>(path.size() * sizeof(wchar_t));
        if (RegGetValueW(children, name, L"MatchedExeFullPath", RRF_RT_REG_SZ, nullptr, path.data(), &bytes) == ERROR_SUCCESS && bytes > sizeof(wchar_t))
            paths << QString::fromWCharArray(path.data(), static_cast<int>(bytes / sizeof(wchar_t)) - 1);
    }
    RegCloseKey(children);
#endif
    return paths;
}

bool is_game_in_foreground() {
#ifdef Q_OS_WIN
    QUERY_USER_NOTIFICATION_STATE state{};
    if (SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN) return true;
    // A recognized game counts in a window too: keys pressed in it are meant for the game.
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    std::wstring buffer(32768, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size());
    const bool named = QueryFullProcessImageNameW(process, 0, buffer.data(), &size);
    CloseHandle(process);
    if (!named) return false;
    const QString exe = QDir::fromNativeSeparators(QString::fromWCharArray(buffer.data(), static_cast<int>(size)));
    // Not cached: Windows lists a game only after it first runs, and checks follow foreground switches.
    for (const auto &game : recognized_game_executables())
        if (QDir::fromNativeSeparators(game).compare(exe, Qt::CaseInsensitive) == 0) return true;
    return false;
#else
    const auto front = mac::other_front_application();
    if (!front || !is_game_category(front->category)) return false;
    for (const auto &window : front->windows)
        for (qsizetype i = 0; i < front->screens.size(); ++i)
            if (covers_screen_area(window, front->screens[i], front->top_insets.value(i))) return true;
    return false;
#endif
}

bool is_game_category(const QString &category) {
    const QString prefix = QStringLiteral("public.app-category.");
    return category.startsWith(prefix) && (category == prefix + "games" || category.endsWith("-games"));
}

bool covers_screen_area(const QRectF &window, const QRectF &screen, double top_inset) {
    return !screen.isEmpty() && window.contains(screen.adjusted(0, top_inset, 0, 0));
}

bool set_window_exclude_from_capture(quintptr hwnd, bool exclude) {
#ifdef Q_OS_WIN
    // Earlier versions take the value as WDA_MONITOR, which records the window as a black box.
    if (exclude && QOperatingSystemVersion::current() < QOperatingSystemVersion::Windows10_2004) {
        SetLastError(ERROR_NOT_SUPPORTED);
        return false;
    }
    return SetWindowDisplayAffinity(to_hwnd(hwnd), exclude ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE) != FALSE;
#else
    return mac::set_exclude_from_capture(hwnd, exclude);
#endif
}

void install_window_behavior() {
#ifndef Q_OS_WIN
    mac::install_window_behavior();
#endif
}

void set_covers_screen(QWidget &window) {
#ifdef Q_OS_WIN
    Q_UNUSED(window);
#else
    window.winId();
    mac::set_covers_screen(*window.windowHandle());
#endif
}

void set_shows_in_place(QWidget &window) {
#ifdef Q_OS_WIN
    Q_UNUSED(window);
#else
    window.setAttribute(Qt::WA_ShowWithoutActivating);
    // Qt hands the attribute on only as it creates the native window.
    if (auto *handle = window.windowHandle()) handle->setProperty("_q_showWithoutActivating", true);
#endif
}

void set_above_topmost(QWidget &window) {
#ifdef Q_OS_WIN
    Q_UNUSED(window);
#else
    window.winId();
    mac::set_above_topmost(*window.windowHandle());
#endif
}

void set_keeps_front(QWidget &window) {
    set_shows_in_place(window);
#ifndef Q_OS_WIN
    window.winId();
    mac::set_keeps_front(*window.windowHandle(), window.focusPolicy() != Qt::NoFocus);
#endif
}

void give_keys_back() {
#ifndef Q_OS_WIN
    mac::yield_keys();
#endif
}

void set_keyboard_panel(QWidget &window) {
#ifdef Q_OS_WIN
    Q_UNUSED(window);
#else
    window.winId();
    mac::set_keeps_front(*window.windowHandle(), true);
#endif
}

void come_forward_for(QDialog &dialog) {
#ifdef Q_OS_WIN
    Q_UNUSED(dialog);
#else
    if (!mac::come_forward()) return;
    const auto *parent = dialog.parentWidget();
    if (!parent || parent->window()->testAttribute(Qt::WA_ShowWithoutActivating)) QObject::connect(&dialog, &QDialog::finished, qApp, [] { mac::go_back(); });
#endif
}

void raise_in_place(QWidget &window) {
#ifdef Q_OS_WIN
    window.raise();
#else
    mac::raise_in_place(window.winId());
#endif
}

void set_thread_cursor(Qt::CursorShape shape) {
#ifdef Q_OS_WIN
    switch (shape) {
    case Qt::ArrowCursor: SetCursor(LoadCursorW(nullptr, IDC_ARROW)); break;
    case Qt::CrossCursor: SetCursor(LoadCursorW(nullptr, IDC_CROSS)); break;
    case Qt::BlankCursor: SetCursor(nullptr); break;
    default: break;
    }
#else
    Q_UNUSED(shape);
#endif
}

bool bring_forward(QWidget *window) {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != QLatin1String("windows")) return false;
    const HWND hwnd = to_hwnd(window->winId());
    // The input that asked for it went to a hook or to the program in front, so the foreground lock applies;
    // sharing that program's input state lifts it.
    const DWORD current_thread = GetCurrentThreadId();
    const HWND foreground = GetForegroundWindow();
    const DWORD foreground_thread = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const bool attached = foreground_thread && foreground_thread != current_thread && AttachThreadInput(current_thread, foreground_thread, TRUE);
    BringWindowToTop(hwnd);
    const bool result = SetForegroundWindow(hwnd);
    if (attached) AttachThreadInput(current_thread, foreground_thread, FALSE);
    return result;
#else
    Q_UNUSED(window);
    return false;
#endif
}

bool set_window_topmost(quintptr hwnd, bool topmost) {
#ifdef Q_OS_WIN
    return SetWindowPos(to_hwnd(hwnd), topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                        SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE) != FALSE;
#else
    return mac::set_topmost(hwnd, topmost);
#endif
}

bool set_window_owner(quintptr hwnd, quintptr owner) {
#ifdef Q_OS_WIN
    SetLastError(0);
    return SetWindowLongPtrW(to_hwnd(hwnd), GWLP_HWNDPARENT, static_cast<LONG_PTR>(owner)) != 0 || GetLastError() == 0;
#else
    Q_UNUSED(hwnd); Q_UNUSED(owner);
    return false;
#endif
}

bool set_window_click_through(quintptr hwnd, bool enabled) {
#ifdef Q_OS_WIN
    const LONG_PTR style = GetWindowLongPtrW(to_hwnd(hwnd), GWL_EXSTYLE);
    const LONG_PTR new_style = enabled ? (style | WS_EX_TRANSPARENT) : (style & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT));
    if (new_style == style) return true;
    SetLastError(0);
    // Returns the previous value, which may itself be 0; LastError tells failure apart.
    return SetWindowLongPtrW(to_hwnd(hwnd), GWL_EXSTYLE, new_style) != 0 || GetLastError() == 0;
#else
    return mac::set_click_through(hwnd, enabled);
#endif
}

void wait_for_composition() {
#ifdef Q_OS_WIN
    DwmFlush();
#endif
}

bool supports_window_corner_preference() {
#ifdef Q_OS_WIN
    // Windows 11 (build 22000) rounds top-level windows and allows opting out per window.
    using RtlGetVersionFn = LONG(WINAPI *)(PRTL_OSVERSIONINFOW);
    static const DWORD build = [] {
        RTL_OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof info;
        if (auto *ntdll = GetModuleHandleW(L"ntdll.dll"))
            if (auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"))) fn(&info);
        return info.dwBuildNumber;
    }();
    return build >= 22000;
#else
    return false;
#endif
}

bool set_window_rounded_corners(quintptr hwnd, bool rounded) {
    if (!supports_window_corner_preference()) return false;
#ifdef Q_OS_WIN
    const int value = rounded ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    return DwmSetWindowAttribute(to_hwnd(hwnd), DWMWA_WINDOW_CORNER_PREFERENCE, &value, sizeof value) == S_OK;
#else
    Q_UNUSED(hwnd); Q_UNUSED(rounded);
    return false;
#endif
}

bool drop_window_shadow(quintptr hwnd) {
#ifdef Q_OS_WIN
    return set_window_rounded_corners(hwnd, false);
#else
    return mac::drop_shadow(hwnd);
#endif
}

void disable_native_frame(quintptr hwnd) {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != "windows") return;
    const std::pair<DWORD, DWORD> attributes[] = {
        {2, 1},            // DWMWA_NCRENDERING_POLICY = DWMNCRP_DISABLED
        {33, 1},           // DWMWA_WINDOW_CORNER_PREFERENCE = DWMWCP_DONOTROUND
        {34, 0xFFFFFFFE},  // DWMWA_BORDER_COLOR = DWMWA_COLOR_NONE
    };
    for (const auto &[attribute, value] : attributes) {
        DWORD native_value = value;
        // Windows 10 rejects the last two; the first still applies.
        DwmSetWindowAttribute(to_hwnd(hwnd), attribute, &native_value, sizeof native_value);
    }
#else
    Q_UNUSED(hwnd);
#endif
}

long long get_last_error() {
#ifdef Q_OS_WIN
    return static_cast<long long>(GetLastError());
#else
    return -1;
#endif
}

#ifdef Q_OS_WIN
bool get_autostart() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, AUTOSTART_REG_KEY, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    const bool found = RegQueryValueExW(key, reinterpret_cast<LPCWSTR>(AUTOSTART_APP_NAME.utf16()), nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(key);
    return found;
}

std::optional<QString> get_autostart_program() {
    const auto *name = reinterpret_cast<LPCWSTR>(AUTOSTART_APP_NAME.utf16());
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, AUTOSTART_REG_KEY, name, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) return std::nullopt;
    std::wstring data(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, AUTOSTART_REG_KEY, name, RRF_RT_REG_SZ, nullptr, data.data(), &size) != ERROR_SUCCESS) return std::nullopt;
    return autostart_program_of(QString::fromWCharArray(data.c_str()));
}
#else
// Starting at sign-in is not set up here yet.
bool get_autostart() { return false; }

std::optional<QString> get_autostart_program() { return std::nullopt; }
#endif

QString autostart_command(const QString &program) { return '"' + program + '"'; }

QString autostart_program_of(const QString &command) {
    // Of a quoted command line with arguments only the program counts.
    const QString trimmed = command.trimmed();
    return trimmed.startsWith('"') ? trimmed.mid(1, trimmed.indexOf('"', 1) - 1) : trimmed;
}

#ifdef Q_OS_WIN
std::optional<QVersionNumber> file_version(const QString &path) {
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(native.c_str(), &handle);
    if (size == 0) return std::nullopt;
    std::vector<BYTE> block(size);
    if (!GetFileVersionInfoW(native.c_str(), 0, size, block.data())) return std::nullopt;
    VS_FIXEDFILEINFO *info = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(block.data(), L"\\", reinterpret_cast<LPVOID *>(&info), &length) || !info || length < sizeof(VS_FIXEDFILEINFO) ||
        info->dwSignature != 0xFEEF04BD)
        return std::nullopt;
    return QVersionNumber{HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS), HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS)};
}

bool startup_approved_disabled(const wchar_t *approved_key, const QString &name) {
    BYTE data[16] = {};
    DWORD size = sizeof(data);
    const auto status = RegGetValueW(HKEY_CURRENT_USER, approved_key, reinterpret_cast<LPCWSTR>(name.utf16()), RRF_RT_REG_BINARY, nullptr, data, &size);
    return status == ERROR_SUCCESS && size > 0 && (data[0] & 1) != 0;
}
#else
std::optional<QVersionNumber> file_version(const QString &) { return std::nullopt; }

bool startup_approved_disabled(const wchar_t *, const QString &) { return false; }
#endif

namespace {
// Read on the settings window's query thread.
std::atomic<int> &disabled_by_system_override() {
    static std::atomic<int> value{-1};
    return value;
}
}

bool autostart_disabled_by_system() {
    if (const int value = disabled_by_system_override(); value >= 0) return value != 0;
    return get_autostart_program() && startup_approved_disabled(STARTUP_APPROVED_REG_KEY, AUTOSTART_APP_NAME);
}

void set_autostart_disabled_by_system_for_test(std::optional<bool> disabled) { disabled_by_system_override() = disabled ? int(*disabled) : -1; }

void set_autostart(bool enabled) {
    // The Run entry is shared with the Python version; tests never write it. A packaged app's
    // registry writes go to a private hive Windows never reads at sign-in.
    if (!test_sandbox_dir().isEmpty() || is_packaged()) return;
#ifdef Q_OS_WIN
    HKEY key = nullptr;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, AUTOSTART_REG_KEY, 0, KEY_SET_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        log_exception(QString("RegOpenKeyEx failed: %1").arg(status), T("设置开机自启"));
        return;
    }
    const auto *name = reinterpret_cast<LPCWSTR>(AUTOSTART_APP_NAME.utf16());
    if (enabled) {
        const QString command = autostart_command(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()));
        status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE *>(command.utf16()), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
        if (status == ERROR_SUCCESS) log_info(T("已写入开机自启注册表项: {exe_path}", {{"exe_path", command}}), "page6");
        else log_exception(QString("RegSetValueEx failed: %1").arg(status), T("设置开机自启"));
    } else {
        // A missing value is fine.
        status = RegDeleteValueW(key, name);
        if (status == ERROR_SUCCESS) log_info(T("已删除开机自启注册表项"), "page6");
        else if (status != ERROR_FILE_NOT_FOUND) log_exception(QString("RegDeleteValue failed: %1").arg(status), T("设置开机自启"));
    }
    RegCloseKey(key);
#else
    Q_UNUSED(enabled);
#endif
}
}
