#include "core/folder_drop.h"
#include <QDir>
#include <QPointer>
#include <atomic>
#include <optional>
#include <string>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl/client.h>
#else
#include "core/platform_utils.h"
#include <QCoreApplication>
#include <QDropEvent>
#include <QMimeData>
#include <QUrl>
#include <QWidget>
#endif

namespace jietuba {
#ifdef Q_OS_WIN
using Microsoft::WRL::ComPtr;

namespace {
QStringList dragged_paths(IDataObject *data) {
    FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium{};
    if (!data || FAILED(data->GetData(&format, &medium))) return {};
    QStringList paths;
    const auto drop = static_cast<HDROP>(medium.hGlobal);
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path(length + 1, L'\0');
        DragQueryFileW(drop, i, path.data(), length + 1);
        paths.append(QDir::cleanPath(QDir::fromNativeSeparators(QString::fromWCharArray(path.c_str(), static_cast<int>(length)))));
    }
    ReleaseStgMedium(&medium);
    return paths;
}

// Explorer refuses a folder dropped into itself or into one inside it.
bool inside_dragged(const QString &folder, const QStringList &dragged) {
    const QString target = QDir::cleanPath(QDir::fromNativeSeparators(folder));
    for (const auto &path : dragged)
        if (target.compare(path, Qt::CaseInsensitive) == 0 || target.startsWith(path.endsWith(u'/') ? path : path + u'/', Qt::CaseInsensitive)) return true;
    return false;
}

// Its prompts and progress are owned by window, so they show above it even when it is topmost.
ComPtr<IDropTarget> shell_drop_target(const QString &folder, HWND window) {
    const QString native = QDir::toNativeSeparators(folder);
    PIDLIST_ABSOLUTE item = nullptr;
    if (FAILED(SHParseDisplayName(reinterpret_cast<PCWSTR>(native.utf16()), nullptr, &item, 0, nullptr))) return nullptr;
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    ComPtr<IDropTarget> target;
    if (SUCCEEDED(SHBindToParent(item, IID_PPV_ARGS(&parent), &child)))
        parent->GetUIObjectOf(window, 1, &child, IID_IDropTarget, nullptr, reinterpret_cast<void **>(target.GetAddressOf()));
    CoTaskMemFree(item);
    return target;
}
}

class FolderDrop::Target final : public IDropTarget {
public:
    Target(FolderAt folder_at, Hovered hovered, Choose choose)
        : folder_at_(std::move(folder_at)), hovered_(std::move(hovered)), choose_(std::move(choose)) {}

    // The owner is going away; a drag still holding this object sees no folders from now on.
    void detach() {
        folder_at_ = nullptr;
        hovered_ = nullptr;
        choose_ = nullptr;
    }

    void set_window(HWND hwnd) {
        hwnd_ = hwnd;
        // Shows the drag image Explorer and other programs give, over this window too.
        if (hwnd && !helper_) CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override {
        if (!object) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *object = static_cast<IDropTarget *>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (left == 0) delete this;
        return left;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *data, DWORD keys, POINTL pt, DWORD *effect) override {
        if (!effect) return E_INVALIDARG;
        if (refuse_while_choosing(effect)) return S_OK;
        data_ = data;
        dragged_.reset();
        keys_ = keys;
        over(keys, pt, effect);
        if (helper_) {
            POINT point{pt.x, pt.y};
            helper_->DragEnter(hwnd_, data, &point, *effect);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD *effect) override {
        if (!effect) return E_INVALIDARG;
        if (refuse_while_choosing(effect)) return S_OK;
        keys_ = keys;
        over(keys, pt, effect);
        if (helper_) {
            POINT point{pt.x, pt.y};
            helper_->DragOver(&point, *effect);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        if (choosing_) return S_OK;
        leave_folder();
        if (helper_) helper_->DragLeave();
        end();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject *data, DWORD keys, POINTL pt, DWORD *effect) override {
        if (!effect) return E_INVALIDARG;
        if (refuse_while_choosing(effect)) return S_OK;
        data_ = data;
        DWORD allowed = *effect;
        over(keys, pt, effect);
        // Before a choice is asked for, so the drag image does not stay over the dialog.
        if (helper_) {
            POINT point{pt.x, pt.y};
            helper_->Drop(data, &point, *effect);
        }
        if (folder_target_ && choice_is_open(allowed, *effect)) choose_effect(keys, pt, allowed, effect);
        if (folder_target_ && *effect != DROPEFFECT_NONE) {
            // Passed on as the folder answers: none once it has moved the files itself, so the source deletes nothing.
            *effect = allowed;
            if (FAILED(folder_target_->Drop(data, keys, pt, effect))) *effect = DROPEFFECT_NONE;
            // The folder's target has taken the drop, which ends its drag too.
            folder_target_.Reset();
        } else {
            *effect = DROPEFFECT_NONE;
        }
        leave_folder();
        end();
        return S_OK;
    }

private:
    ~Target() = default;

    // While choose_ runs a dialog, another drag may still come over the window; it finds nothing here.
    bool refuse_while_choosing(DWORD *effect) const {
        if (choosing_) *effect = DROPEFFECT_NONE;
        return choosing_;
    }

    // The buttons are up by the time of the drop, so a right-button drag, which gets Explorer's menu, shows only in the
    // keys of the last move.
    bool choice_is_open(DWORD allowed, DWORD effect) {
        constexpr DWORD BOTH = DROPEFFECT_COPY | DROPEFFECT_MOVE;
        return choose_ && (allowed & BOTH) == BOTH && (effect == DROPEFFECT_COPY || effect == DROPEFFECT_MOVE) &&
               !(keys_ & (MK_CONTROL | MK_SHIFT | MK_ALT | MK_RBUTTON)) && !dragged().isEmpty();
    }

    // Has the folder's target do what is chosen, as with the key Explorer has for it.
    void choose_effect(DWORD &keys, POINTL pt, DWORD &allowed, DWORD *effect) {
        // The owner may go away while its dialog runs, which clears choose_.
        const Choose choose = choose_;
        choosing_ = true;
        const Action action = choose(folder_, dragged());
        choosing_ = false;
        *effect = DROPEFFECT_NONE;
        if (action == Action::NONE) return;
        allowed = action == Action::COPY ? DROPEFFECT_COPY : DROPEFFECT_MOVE;
        keys |= action == Action::COPY ? MK_CONTROL : MK_SHIFT;
        *effect = allowed;
        if (FAILED(folder_target_->DragOver(keys, pt, effect))) *effect = DROPEFFECT_NONE;
    }

    // Follows the cursor onto another folder, or off them, and takes the effect from the folder's own target.
    void over(DWORD keys, POINTL pt, DWORD *effect) {
        const DWORD allowed = *effect;
        *effect = DROPEFFECT_NONE;
        const QString folder = folder_at_ ? folder_at_(QPoint(pt.x, pt.y)) : QString();
        if (folder != folder_) {
            leave_folder();
            folder_ = folder;
            if (!folder.isEmpty() && !inside_dragged(folder, dragged())) folder_target_ = shell_drop_target(folder, hwnd_);
            if (folder_target_) {
                *effect = allowed;
                if (FAILED(folder_target_->DragEnter(data_.Get(), keys, pt, effect))) {
                    folder_target_.Reset();
                    *effect = DROPEFFECT_NONE;
                }
            }
        } else if (folder_target_) {
            *effect = allowed;
            if (FAILED(folder_target_->DragOver(keys, pt, effect))) *effect = DROPEFFECT_NONE;
        }
        show(*effect != DROPEFFECT_NONE ? folder_ : QString());
    }

    // Read once a folder is reached: a drag out of this program writes its files only when they are asked for.
    const QStringList &dragged() {
        if (!dragged_) dragged_ = dragged_paths(data_.Get());
        return *dragged_;
    }

    void leave_folder() {
        if (folder_target_) folder_target_->DragLeave();
        folder_target_.Reset();
        folder_.clear();
    }

    void show(const QString &folder) {
        if (folder == shown_) return;
        shown_ = folder;
        if (hovered_) hovered_(folder);
    }

    void end() {
        data_.Reset();
        dragged_.reset();
        show({});
    }

    std::atomic<ULONG> refs_{1};
    FolderAt folder_at_;
    Hovered hovered_;
    Choose choose_;
    bool choosing_ = false;
    // As of the last move of the drag.
    DWORD keys_ = 0;
    HWND hwnd_ = nullptr;
    ComPtr<IDropTargetHelper> helper_;
    ComPtr<IDataObject> data_;
    std::optional<QStringList> dragged_;
    // The folder under the cursor, and its target when a drop may go there.
    QString folder_;
    ComPtr<IDropTarget> folder_target_;
    QString shown_;
};

FolderDrop::FolderDrop(FolderAt folder_at, Hovered hovered, Choose choose)
    : target_(new Target(std::move(folder_at), std::move(hovered), std::move(choose))) {}

FolderDrop::~FolderDrop() {
    target_->detach();
    if (hwnd_ && IsWindow(reinterpret_cast<HWND>(hwnd_))) RevokeDragDrop(reinterpret_cast<HWND>(hwnd_));
    target_->Release();
}

bool FolderDrop::attach(quintptr hwnd) {
    const auto window = reinterpret_cast<HWND>(hwnd);
    if (!window || !IsWindow(window)) return false;
    // Whatever is registered goes, Qt's target included: this window takes no other drops.
    RevokeDragDrop(window);
    if (FAILED(RegisterDragDrop(window, target_))) return false;
    hwnd_ = hwnd;
    target_->set_window(window);
    return true;
}

IDropTarget *FolderDrop::target() const { return target_; }
#else
// Qt's drag events of the window and its children; a drop copies into the folder, never moves.
class FolderDrop::Target final : public QObject {
public:
    Target(FolderAt folder_at, Hovered hovered) : folder_at_(std::move(folder_at)), hovered_(std::move(hovered)) {}

    QPointer<QWidget> window;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        const auto type = event->type();
        if (type != QEvent::DragEnter && type != QEvent::DragMove && type != QEvent::DragLeave && type != QEvent::Drop) return false;
        auto *widget = qobject_cast<QWidget *>(watched);
        if (!widget || !window || widget->window() != window) return false;
        if (type == QEvent::DragLeave) {
            show({});
            return true;
        }
        auto *drag = static_cast<QDropEvent *>(event);
        QStringList sources;
        for (const auto &url : drag->mimeData()->urls())
            if (url.isLocalFile()) sources.append(QDir::cleanPath(url.toLocalFile()));
        QString folder = folder_at_(widget->mapToGlobal(drag->position().toPoint()));
        // A folder dropped into itself or into one inside it is refused.
        for (const auto &source : sources)
            if (folder.compare(source, Qt::CaseInsensitive) == 0 || folder.startsWith(source + u'/', Qt::CaseInsensitive)) folder.clear();
        const bool allowed = !sources.isEmpty() && !folder.isEmpty();
        show(allowed && type != QEvent::Drop ? folder : QString());
        if (allowed) {
            drag->setDropAction(Qt::CopyAction);
            drag->accept();
            if (type == QEvent::Drop) copy_into_folder(sources, folder, {});
        } else if (type == QEvent::DragEnter) {
            // Entering is accepted all the same, so that moves over the window keep coming.
            drag->setDropAction(Qt::CopyAction);
            drag->accept();
        } else {
            drag->setDropAction(Qt::IgnoreAction);
            drag->ignore();
        }
        return true;
    }

private:
    void show(const QString &folder) {
        if (folder == shown_) return;
        shown_ = folder;
        if (hovered_) hovered_(folder);
    }

    FolderAt folder_at_;
    Hovered hovered_;
    QString shown_;
};

FolderDrop::FolderDrop(FolderAt folder_at, Hovered hovered, Choose) : target_(new Target(std::move(folder_at), std::move(hovered))) {
    QCoreApplication::instance()->installEventFilter(target_);
}

FolderDrop::~FolderDrop() { delete target_; }

bool FolderDrop::attach(quintptr view) {
    target_->window = QWidget::find(static_cast<WId>(view));
    if (!target_->window) return false;
    target_->window->setAcceptDrops(true);
    return true;
}

IDropTarget *FolderDrop::target() const { return nullptr; }
#endif
}
