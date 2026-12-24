#pragma once
#include "clipboard/core/models.h"
#include <QByteArray>
#include <QElapsedTimer>
#include <QList>
#include <QString>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

struct JbClipboard;

namespace jietuba::clipboard {
// Clipboard history over the native pyclipboard backend; one per process. Failures are
// logged and reported as empty results, as the reference wrapper does.
class ClipboardManager {
public:
    using Callback = std::function<void(const ClipboardItem &)>;

    static ClipboardManager &instance();
    ClipboardManager(const ClipboardManager &) = delete;
    ClipboardManager &operator=(const ClipboardManager &) = delete;

    bool is_available() const { return backend() != nullptr; }
    // Reopens the backend on db_path (empty: the saved path) and resumes monitoring.
    bool reset_storage(const QString &db_path = {});
    // The path the database is opened from, or would be while it is unavailable: the saved one, else the default.
    QString configured_db_path() const;
    // Runs once, on the thread that calls reset_storage, when the database opens after it was unavailable.
    void set_recovered_handler(std::function<void()> handler);
    // Stops monitoring and closes the database before its files are moved; ends a pause_for_update.
    bool release_storage();
    std::optional<QString> get_db_path() const;
    std::optional<QString> get_images_dir() const;
    // Passes the history limit (the backend trims on insert) and whether copies marked private are recorded.
    void apply_settings();

    // callback runs on the watcher thread for each recorded item.
    void start_monitoring(Callback callback = {});
    void stop_monitoring();
    // Drops the callback without stopping the watcher, for its owner going away.
    void clear_callback();
    bool is_monitoring() const;
    // Busy (false) while image encoding or storage writes are active.
    bool pause_for_update();
    void resume_after_update();
    size_t pending_writes() const;

    // ungrouped_only leaves out items that belong to a group.
    QList<ClipboardItem> get_history(qint64 offset = 0, qint64 limit = 50, const std::optional<QString> &search = std::nullopt, const FilterRule &filter = {},
                                     std::optional<qint64> start_time = std::nullopt, std::optional<qint64> end_time = std::nullopt, bool ungrouped_only = false);
    // Source apps in the history with their item counts, most first; this application's builds come as OWN_SOURCE_APP.
    QList<QPair<QString, qint64>> source_apps();
    qint64 get_total_count();
    QList<ClipboardItem> search(const QString &keyword, qint64 limit = 50);
    std::optional<ClipboardItem> get_item(qint64 item_id);
    bool delete_item(qint64 item_id);
    // keep_grouped keeps items that belong to a group.
    bool clear_history(bool keep_grouped = false);
    // Keeps pinned and grouped items. vacuum also shrinks the database file, which takes
    // time in proportion to what is kept; false only removes the rows.
    bool clear_unpinned_ungrouped(bool vacuum = true);
    // Single-file storage (rollback journal) instead of WAL, so a sync folder always uploads a complete database.
    // The mode is stored in the database file. Switching fails while another program has the database open.
    bool single_file() const;
    bool set_single_file(bool on);
    std::optional<qint64> add_item(const QString &content, const QString &content_type = "text", const std::optional<QString> &title = std::nullopt);
    bool update_item(qint64 item_id, const QString &content, const std::optional<QString> &title = std::nullopt);
    // The new pinned state.
    bool toggle_pin(qint64 item_id);
    // Writes the item to the system clipboard and counts the paste.
    bool paste_item(qint64 item_id, bool with_html = true, bool move_to_top = false);
    // Writes the files a path item names to the clipboard; false when none of them exists.
    bool paste_as_files(qint64 item_id);
    // Merges several items into one clipboard write; the ids actually used, empty when nothing was written.
    QList<qint64> paste_items(const QList<qint64> &item_ids, bool with_html = true, bool move_to_top = false, const QString &separator = "\n",
                              bool plain_text = false, const QString &layout = "vertical", bool keep_in_history = false);
    std::optional<QByteArray> get_image_data(const QString &image_id);

    // filter_rule is required for a filter group and ignored for the others.
    std::optional<qint64> create_group(const QString &name, const std::optional<QString> &color = std::nullopt, const std::optional<QString> &icon = std::nullopt,
                                       int group_type = 0, const std::optional<FilterRule> &filter_rule = std::nullopt);
    QList<Group> get_groups();
    // How many items a group holds, and the other groups that take every one of them, in the groups' order.
    struct GroupContents {
        qint64 count = 0;
        QList<qint64> accepted_by;
    };
    GroupContents group_contents(qint64 group_id);
    // Its items go to the group move_to, placed there as move_items_to_group places them, or back to the history.
    bool delete_group(qint64 group_id, std::optional<qint64> move_to = std::nullopt);
    bool rename_group(qint64 group_id, const QString &name);
    bool update_group(qint64 group_id, const QString &name, const std::optional<QString> &color = std::nullopt, const std::optional<QString> &icon = std::nullopt,
                      int group_type = 0, const std::optional<FilterRule> &filter_rule = std::nullopt);
    // The Rust core refuses items the group does not take (see group_accepts), and then moves none of them. The items
    // new to the group go in as one block in the given order, first or last by the clipboard_group_add_position setting.
    bool move_items_to_group(const QList<qint64> &item_ids, std::optional<qint64> group_id);
    bool move_to_group(qint64 item_id, std::optional<qint64> group_id = std::nullopt);
    bool move_group_between(qint64 group_id, std::optional<qint64> before_id = std::nullopt, std::optional<qint64> after_id = std::nullopt);
    bool move_item_between(qint64 item_id, std::optional<qint64> before_id = std::nullopt, std::optional<qint64> after_id = std::nullopt);
    QList<ClipboardItem> get_by_group(std::optional<qint64> group_id = std::nullopt, qint64 offset = 0, qint64 limit = 50);
    // A page of one group with the filters applied before paging; the search matches content or title.
    QList<ClipboardItem> get_group_items(qint64 group_id, qint64 offset, qint64 limit, const std::optional<QString> &search, const FilterRule &filter,
                                         std::optional<qint64> start_time, std::optional<qint64> end_time);

    // Without a saved path the database lives under the application data folder.
    static QString default_db_path();
    static quint64 max_stitched_pixels();
    // pyclipboard.set_clipboard_text; false with *error on failure.
    static bool set_clipboard_text(const QString &text, QString *error = nullptr);
    // The same; the program's own history skips this write.
    static bool set_clipboard_text_unrecorded(const QString &text, QString *error = nullptr);

private:
    ClipboardManager();
    QString resolve_db_path(const QString &db_path) const;
    qint64 history_limit() const;
    void open(const QString &db_path);
    // Each call holds its own reference: a background paste or size scan still running when
    // the storage is released keeps the database open until it returns.
    std::shared_ptr<JbClipboard> backend() const;
    void set_backend(std::shared_ptr<JbClipboard> backend);
    void drop_backend();
    static void on_native_item(const char *item_json, void *user);
    static void on_native_failure(bool disk_full, const char *message, void *user);
    void on_item(const ClipboardItem &item, qint64 encoded_sizes);

    mutable std::mutex backend_lock_;
    std::shared_ptr<JbClipboard> backend_;
    Callback callback_;
    std::function<void()> recovered_handler_;
    // When a copy that could not be recorded was last reported; used on the watcher thread only.
    QElapsedTimer failure_reported_;
    bool resume_monitoring_after_reset_ = false;
};
}
