#include "pin/pin_session.h"
#include "canvas/items/background_item.h"
#include "canvas/scene.h"
#include "canvas/undo.h"
#include "core/constants.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/save.h"
#include "pin/pin_animation.h"
#include "pin/pin_canvas.h"
#include "pin/pin_canvas_view.h"
#include "pin/pin_file_card.h"
#include "pin/pin_manager.h"
#include "pin/pin_text_content.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QSet>
#include <algorithm>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#endif

namespace jietuba {
namespace {
const QString STATE_SUFFIX = ".pin";
const QString CLOSED_SUFFIX = ".closed";
constexpr int FINISH_TIMEOUT_MS = 10000;
// Pins too many for the computer would hang the program again at every start.
constexpr int MAX_RESTORED = 10;

qint64 now_ms() { return QDateTime::currentMSecsSinceEpoch(); }

// Sorts by when the pin was made, for whoever looks into the folder.
QString new_id() {
    return QDateTime::currentDateTime().toString("yyyyMMdd-HHmmsszzz") + QString("-%1").arg(QRandomGenerator::global()->bounded(0x10000), 4, 16, QChar('0'));
}

// The id a file in the folder belongs to; empty for files that are not ours.
QString id_of(const QString &file_name) {
    static const QRegularExpression ours(R"(^(\d{8}-\d{9}-[0-9a-f]{4})\.)");
    return ours.match(file_name).captured(1);
}

QStringList files_of(const QDir &folder, const QString &id) { return folder.entryList({id + ".*"}, QDir::Files); }

QSet<QString> ids_in(const QDir &folder) {
    QSet<QString> ids;
    for (const auto &name : folder.entryList(QDir::Files))
        if (const auto id = id_of(name); !id.isEmpty()) ids.insert(id);
    return ids;
}

// The state goes first: without it the rest is only leftovers. While another program keeps it from being
// removed, a mark beside it tells the next start that this pin was closed.
void remove_files(const QDir &folder, const QString &id) {
    const auto state = folder.filePath(id + STATE_SUFFIX), mark = folder.filePath(id + CLOSED_SUFFIX);
    const bool left = !QFile::remove(state) && QFile::exists(state);
    if (left) {
        const bool marked = QFile(mark).open(QIODevice::WriteOnly);
        log_warning(marked ? T("钉图存档暂时删不掉，下次启动时再清理: {id}", {{"id", id}}) : T("钉图存档删不掉: {id}", {{"id", id}}), "PinSession");
    }
    for (const auto &name : files_of(folder, id))
        if (!left || !name.endsWith(CLOSED_SUFFIX)) QFile::remove(folder.filePath(name));
}

void remove_all_files(const QDir &folder) {
    for (const auto &id : ids_in(folder)) remove_files(folder, id);
    // Only when nothing else is in it.
    QDir().rmdir(folder.absolutePath());
}

// Under its name only once it is whole, so that a file with this name need not be written again.
bool write_media(const QString &path, const QImage &image, const AnimationFile *animation) {
    if (QFile::exists(path)) return true;
    const QString part = path + ".part";
    SaveOptions options;
    options.png = SaveOptions::PngCompression::Low;
    const bool ok = animation ? SaveService::copy_animation_file(animation->path(), part) : SaveService::save_qimage_to_path(image, part, "PNG", options);
    return ok && QFile::rename(part, path);
}

// The media before the state that names it. A state that is the same is not written again.
bool write_files(const QDir &folder, const QString &id, const PinState &state, const QImage &image, const AnimationFile *animation) {
    if (!folder.mkpath(".")) return false;
    if (!state.media.isEmpty() && !write_media(folder.filePath(state.media), image, animation)) return false;
    const auto bytes = state.to_bytes();
    const auto path = folder.filePath(id + STATE_SUFFIX);
    if (QFile old(path); old.open(QIODevice::ReadOnly) && old.readAll() == bytes) return true;
    return SaveService::save_encoded_file(bytes, path);
}

// Whether the media file is there with all of it; after a power cut its end may be missing.
bool media_whole(const QString &path) {
    QFile file(path);
    if (!file.exists()) return false;
    // One held by another program is taken for whole.
    if (!path.endsWith(".png") || !file.open(QIODevice::ReadOnly)) return true;
    static const QByteArray end("IEND\xae\x42\x60\x82", 8);
    return file.size() > end.size() && file.seek(file.size() - end.size()) && file.read(end.size()) == end;
}

QImage read_picture(const QString &path) {
    QImageReader reader(path, "png");
    // A long screenshot can be over Qt's limit, which is the whole program's and only ever raised here.
    const auto size = reader.size();
    const auto megabytes = static_cast<int>(qint64(size.width()) * size.height() * 8 >> 20) + 1;
    if (const int limit = QImageReader::allocationLimit(); limit > 0 && limit < megabytes) QImageReader::setAllocationLimit(megabytes);
    return reader.read();
}

// The pins to open again; the rest is removed, but for files of a later version.
QList<std::pair<QString, PinState>> read_folder(const QDir &folder) {
    QList<std::pair<QString, PinState>> pins;
    for (const auto &id : ids_in(folder)) {
        if (QFile::exists(folder.filePath(id + CLOSED_SUFFIX))) {
            remove_files(folder, id);
            continue;
        }
        QFile file(folder.filePath(id + STATE_SUFFIX));
        PinState state;
        auto read = PinStateRead::Damaged;
        if (file.exists()) {
            // One that cannot be opened now, held by another program, is there again next time.
            if (!file.open(QIODevice::ReadOnly)) continue;
            read = read_pin_state(file.readAll(), state);
            file.close();
        }
        if (read == PinStateRead::Later) continue;
        if (read == PinStateRead::Ok && (state.media.isEmpty() || media_whole(folder.filePath(state.media)))) {
            pins.append({id, std::move(state)});
            continue;
        }
        log_warning(T("钉图存档不完整，已删除: {id}", {{"id", id}}), "PinSession");
        remove_files(folder, id);
    }
    if (pins.size() <= MAX_RESTORED) return pins;
    log_info(T("上次开着 {total} 个钉图，只恢复最近用过的 {count} 个", {{"total", static_cast<int>(pins.size())}, {"count", MAX_RESTORED}}), "PinSession");
    std::sort(pins.begin(), pins.end(), [](const auto &a, const auto &b) { return a.second.raised > b.second.raised; });
    for (const auto &[id, state] : std::as_const(pins).sliced(MAX_RESTORED)) remove_files(folder, id);
    pins.resize(MAX_RESTORED);
    return pins;
}

// Work for a pool thread, which an exception must not leave.
template <typename Work>
auto guarded(Work work) {
    return [work = std::move(work)]() mutable {
        try {
            work();
        } catch (const std::exception &e) {
            log_exception(e, T("钉图存档"), false);
        }
    };
}
}

struct PinSession::Loaded {
    QString id;
    PinState state;
    QImage image;
    std::unique_ptr<PinTextContent> text;
    std::optional<PinFileCard> card;
    std::optional<AnimationSource> animation;
};

// Watches one open pin for anything a pin opened again should have.
class PinSession::Tracked : public QObject {
public:
    Tracked(PinSession *session, PinWindow *pin, const QString &id, qint64 raised) : QObject(session), pin(pin), id(id), raised(raised), session_(session) {
        timer_.setSingleShot(true);
        connect(&timer_, &QTimer::timeout, this, &Tracked::save);
        connect(pin, &PinWindow::changed, this, [this] { touch(session_->delays_.change); });
        connect(pin, &PinWindow::closing, this, [this] { session_->on_closing(this); });
        // Taken down without closing, as at the end of the program.
        connect(pin, &QObject::destroyed, this, [this] {
            session_->tracked_.removeAll(this);
            deleteLater();
        });
        pin->installEventFilter(this);
        pin->view->viewport()->installEventFilter(this);
    }
    // Not put off by further changes, or a long drag would never be written.
    void touch(int delay) {
        if (timer_.isActive() && !retrying_) return;
        retrying_ = false;
        timer_.start(delay);
    }
    bool pending() const { return timer_.isActive(); }
    void written(bool ok) {
        writing_ = false;
        if (ok || timer_.isActive()) return;
        retrying_ = true;
        timer_.start(session_->delays_.retry);
    }
    // The pin is on its way out; what still happens to it does not count.
    void stop() {
        timer_.stop();
        pin->disconnect(this);
        pin->removeEventFilter(this);
        pin->view->viewport()->removeEventFilter(this);
        deleteLater();
    }
    PinWindow *const pin;
    const QString id;
    qint64 raised;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::Paint) {
            // Whatever changes the annotations repaints them, also what no undo step tells, such as a new
            // color. An animation paints all the time and has none.
            if (watched != pin && pin->annotatable()) touch(session_->delays_.change);
        } else if (event->type() == QEvent::WindowActivate && watched == pin) {
            raised = now_ms();
            touch(session_->delays_.change);
        }
        return false;
    }

private:
    // One write at a time: on a slow disk the next one waits here, and takes the pin as it is by then.
    void save() {
        retrying_ = false;
        if (writing_) {
            timer_.start(session_->delays_.change);
            return;
        }
        writing_ = true;
        session_->write(PinSession::read(*this));
    }
    PinSession *session_;
    QTimer timer_;
    bool writing_ = false;
    // The timer runs for a write that failed, not for a change.
    bool retrying_ = false;
};

PinSession::PinSession(ToolSettingsManager *config, QObject *parent) : PinSession(config, default_folder(), Delays{}, parent) {}

PinSession::PinSession(ToolSettingsManager *config, const QString &folder, Delays delays, QObject *parent)
    : QObject(parent), config_(config), folder_(folder), delays_(delays) {
    // Neither the pins nor other programs wait for the files.
    files_.setMaxThreadCount(1);
    files_.setThreadPriority(QThread::LowPriority);
    loaders_.setMaxThreadCount(std::max(1, QThread::idealThreadCount() / 2));
    closed_timer_.setSingleShot(true);
    connect(&closed_timer_, &QTimer::timeout, this, &PinSession::remove_closed);
    connect(PinManager::instance(), &PinManager::pin_created, this, [this](PinWindow *pin) {
        if (!following_ || opening_) return;
        track(pin, new_id(), now_ms());
        tracked_.last()->touch(delays_.first);
    });
}

PinSession::~PinSession() {
    // Results still on their way are dropped with this object.
    loaders_.clear();
    loaders_.waitForDone();
    files_.waitForDone();
}

QString PinSession::default_folder() { return QDir(get_app_data_dir()).filePath("Pins"); }

void PinSession::start() {
    if (config_->get_pin_restore_on_start()) {
        follow();
        restore();
    } else if (QFileInfo::exists(folder_)) {
        files_.start(guarded([folder = QDir(folder_)] { remove_all_files(folder); }));
    }
}

void PinSession::apply_setting() {
    const bool wanted = config_->get_pin_restore_on_start();
    if (finished_ || wanted == following_) return;
    if (wanted) follow();
    else stop_following();
}

void PinSession::follow() {
    following_ = true;
    auto raised = now_ms();
    for (auto *pin : PinManager::instance()->get_all_pins()) {
        if (pin->is_closed()) continue;
        track(pin, new_id(), raised++);
        tracked_.last()->touch(delays_.first);
    }
}

void PinSession::stop_following() {
    following_ = false;
    qDeleteAll(std::exchange(tracked_, {}));
    closed_timer_.stop();
    closed_.clear();
    files_.start(guarded([folder = QDir(folder_)] { remove_all_files(folder); }));
}

void PinSession::track(PinWindow *pin, const QString &id, qint64 raised) { tracked_.append(new Tracked(this, pin, id, raised)); }

PinSession::Save PinSession::read(const Tracked &tracked) {
    const auto *pin = tracked.pin;
    Save save;
    save.id = tracked.id;
    auto &state = save.state;
    state.placement = pin->placement();
    state.raised = tracked.raised;
    state.image_size = pin->orig_size();
    auto *scene = pin->canvas ? pin->canvas->scene : nullptr;
    if (const auto *animation = pin->animation()) {
        const auto &source = animation->source();
        const auto suffix = QFileInfo(source.path()).suffix().toLower();
        state.kind = PinState::Kind::Animation;
        state.media = tracked.id + "." + (suffix.isEmpty() ? QString::fromLatin1(source.format) : suffix);
        state.animation_path = source.file_path;
        save.animation = source.file;
    } else if (const auto *text = pin->text_content()) {
        state.kind = PinState::Kind::Text;
        state.text = text->text();
        state.html = text->source_html();
        state.formatted = pin->text_formatted();
    } else if (const auto *card = pin->file_card()) {
        state.kind = PinState::Kind::Files;
        state.files = card->files();
        state.card_size = card->size();
    } else if (scene) {
        state.media = tracked.id + ".png";
        save.image = scene->background->image();
        state.device_pixel_ratio = save.image.devicePixelRatio();
    }
    if (!scene || !pin->annotatable()) return save;
    for (const auto *item : scene->annotations_in(scene->scene_rect)) {
        auto record = record_item(item);
        // A text box still without text.
        if (!record || (record->values.contains("text") && record->values.value("text").toString().isEmpty())) continue;
        state.items.append(*std::move(record));
    }
    state.next_number = NumberSequence::get_next_number(scene);
    return save;
}

void PinSession::write(Save save) {
    files_.start(guarded([this, folder = QDir(folder_), save = std::move(save)] {
        bool ok = false;
        // The answer comes also when writing throws.
        const auto answer = qScopeGuard([&] { QMetaObject::invokeMethod(this, [this, id = save.id, ok] { written(id, ok); }, Qt::QueuedConnection); });
        ok = write_files(folder, save.id, save.state, save.image, save.animation.get());
    }));
}

void PinSession::written(const QString &id, bool ok) {
    if (!ok && !write_failed_) log_warning(T("钉图存档写入失败: {folder}", {{"folder", QDir::toNativeSeparators(folder_)}}), "PinSession");
    write_failed_ = !ok;
    for (auto *tracked : std::as_const(tracked_))
        if (tracked->id == id) tracked->written(ok);
}

void PinSession::on_closing(Tracked *tracked) {
    Closed closed{tracked->id, std::nullopt};
    if (tracked->pending()) closed.unsaved = read(*tracked);
    tracked_.removeAll(tracked);
    tracked->stop();
    closed_.append(std::move(closed));
    closed_timer_.start(delays_.closed);
}

void PinSession::remove_closed() {
    QStringList ids;
    for (const auto &closed : std::exchange(closed_, {})) ids.append(closed.id);
    files_.start(guarded([folder = QDir(folder_), ids] {
        for (const auto &id : ids) remove_files(folder, id);
    }));
}

void PinSession::finish() {
    if (finished_) return;
    finished_ = true;
    loaders_.clear();
    ready_.clear();
    closed_timer_.stop();
    for (auto &closed : std::exchange(closed_, {}))
        if (closed.unsaved) write(*std::move(closed.unsaved));
    for (auto *tracked : std::as_const(tracked_))
        if (tracked->pending()) write(read(*tracked));
    qDeleteAll(std::exchange(tracked_, {}));
    following_ = false;
    if (files_.waitForDone(FINISH_TIMEOUT_MS)) return;
    // Only the write that hangs is waited for from here on.
    files_.clear();
    log_warning(T("退出时钉图存档未写完"), "PinSession");
}

void PinSession::restore() {
    restoring_ = true;
    files_.start(guarded([this, folder = QDir(folder_)] {
        auto pins = std::make_shared<QList<std::pair<QString, PinState>>>();
        // The answer comes also when reading fails.
        const auto answer = qScopeGuard([this, pins] {
            QMetaObject::invokeMethod(this, [this, pins] {
                waiting_ = static_cast<int>(pins->size());
                for (auto &[id, state] : *pins) load(id, std::move(state));
                if (!waiting_) open_next();
            }, Qt::QueuedConnection);
        });
        *pins = read_folder(folder);
    }));
}

void PinSession::load(const QString &id, PinState state) {
    auto loaded = std::make_shared<Loaded>();
    loaded->id = id;
    loaded->state = std::move(state);
    if (loaded->state.kind == PinState::Kind::Text) {
        const auto &text = loaded->state;
        PinTextContent::build_async(text.text, text.html, text.formatted, this, [this, loaded](std::unique_ptr<PinTextContent> content) {
            loaded->text = std::move(content);
            if (loaded->text) loaded->image = loaded->text->take_page();
            arrive(loaded);
        });
        return;
    }
    loaders_.start(guarded([this, loaded, folder = QDir(folder_)] {
        const auto answer = qScopeGuard([this, loaded] { QMetaObject::invokeMethod(this, [this, loaded] { arrive(loaded); }, Qt::QueuedConnection); });
        const auto &state = loaded->state;
        if (state.kind == PinState::Kind::Files) {
#ifdef Q_OS_WIN
            // The shell's icons want COM on the thread asking for them.
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const auto release = qScopeGuard([com] {
                if (SUCCEEDED(com)) CoUninitialize();
            });
#endif
            PinFileCard card(state.files, state.card_size);
            card.load_icons();
            loaded->image = card.render(card.size());
            loaded->card = std::move(card);
        } else if (state.kind == PinState::Kind::Animation) {
            loaded->animation = load_animation(folder.filePath(state.media), state.animation_path);
            if (loaded->animation) loaded->image = loaded->animation->first_frame;
        } else {
            loaded->image = read_picture(folder.filePath(state.media));
            loaded->image.setDevicePixelRatio(state.device_pixel_ratio);
        }
    }));
}

void PinSession::arrive(std::shared_ptr<Loaded> loaded) {
    ready_.append(std::move(loaded));
    // Those that arrive together still open one per turn of the event loop, so input and painting get theirs.
    if (ready_.size() == 1) QTimer::singleShot(0, this, &PinSession::open_next);
}

void PinSession::open_next() {
    if (!ready_.isEmpty()) {
        const auto lowest = std::min_element(ready_.begin(), ready_.end(), [](const auto &a, const auto &b) { return a->state.raised < b->state.raised; });
        const auto loaded = *lowest;
        ready_.erase(lowest);
        --waiting_;
        // The switch may have gone off meanwhile.
        if (following_) {
            try {
                open(*loaded);
            } catch (const std::exception &e) {
                log_exception(e, T("恢复钉图"), false);
            }
        }
    }
    if (!ready_.isEmpty()) {
        QTimer::singleShot(0, this, &PinSession::open_next);
    } else if (!waiting_ && restoring_) {
        restoring_ = false;
        const auto count = static_cast<int>(std::exchange(opened_, {}).size());
        if (count) {
            log_info(T("已恢复上次的 {count} 个钉图", {{"count", count}}), "PinSession");
            request_trim_working_set(1500);
        }
        emit restored(count);
    }
}

void PinSession::open(Loaded &loaded) {
    const auto &state = loaded.state;
    if (loaded.image.isNull()) {
        // Kept: the file may only be held by another program now.
        log_warning(T("钉图存档读不出内容: {id}", {{"id", loaded.id}}), "PinSession");
        return;
    }
    opening_ = true;
    const auto done = qScopeGuard([this] { opening_ = false; });
    auto *manager = PinManager::instance();
    auto *pin = manager->restore_pin(loaded.image, state.placement, config_);
    if (loaded.text) pin->set_text_content(std::move(loaded.text));
    else if (loaded.card) pin->open_files(*loaded.card);
    else if (loaded.animation) pin->open_animation(*std::move(loaded.animation));
    if (pin->annotatable()) pin->canvas->restore_items(state.items, state.next_number);
    // The screen it was on may be gone.
    QList<QRect> screens;
    for (const auto *screen : QGuiApplication::screens()) screens.append(screen->geometry());
    if (const auto there = rect_on_screens(pin->geometry(), screens); there != pin->geometry()) pin->move(there.topLeft());
    // One that took longer to load than those it stood under.
    const Opened *above = nullptr;
    for (const auto &other : std::as_const(opened_)) {
        if (other.raised <= state.raised || !other.pin || other.pin->is_closed() || other.pin->placement().on_top != state.placement.on_top) continue;
        if (!above || other.raised < above->raised) above = &other;
    }
    if (above) PinManager::stack_below(pin, above->pin);
    opened_.append({pin, state.raised});
    track(pin, loaded.id, state.raised);
}
}
