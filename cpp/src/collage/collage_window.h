#pragma once
#include "canvas/canvas_host.h"
#include "collage/collage_compose.h"
#include "collage/collage_document.h"
#include "collage/collage_edit.h"
#include "collage/collage_history.h"
#include "collage/collage_import.h"
#include "collage/collage_snapshot.h"
#include "ui/fluent_lite/frameless.h"
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

class QDragEnterEvent;
class QDropEvent;

class QHBoxLayout;

namespace jietuba {
class CollageActionBar;
class CollageAnnotator;
class CollageCard;
class CollageList;
class CollagePreview;
class CollageSettingsPanel;
class TitleBarPinButton;
class WaitBar;

// 拼图窗口：顶部一行设置，左边缩略图条，其余是预览，底部通栏是输出。同一时间只开一个。
// 标注时顶部换成绘制工具的设置，画布左边多一栏工具，其余不动。
// 读图、解码、处理大图和写盘都在后台，界面线程一次不占超过一帧。
class CollageWindow : public FramelessWindow, public CanvasHost {
    Q_OBJECT
public:
    static constexpr int MINIMUM_WIDTH = 1040;
    static constexpr int MINIMUM_HEIGHT = 620;
    static constexpr int DEFAULT_WIDTH = 1220;
    static constexpr int DEFAULT_HEIGHT = 740;
    static constexpr int LIST_WIDTH = 140;
    // 复制、钉图要把整张图交给系统，超过这个像素数就只允许保存。
    static constexpr qint64 MAX_SHARE_PIXELS = 60000000;
    // 生成超过这么久才出现「正在生成」卡片，短的等待不闪一下。
    static constexpr int BUSY_DELAY_MS = 250;
    // 候选里放最近几张剪贴板图片。
    static constexpr int HISTORY_LIMIT = 12;

    enum class Output { Copy, Save, Pin };
    // 各种输出的去处；测试里换成记录用的，默认写剪贴板、弹保存对话框、开钉图。
    struct Delivery {
        std::function<void(const QImage &)> copy;
        // 写完（或取消、失败）后以是否保存了调用 done，可以在返回之后。
        std::function<void(QWidget *parent, const QImage &, const QString &base_name, std::function<void(bool saved)> done)> save;
        // 返回有没有钉成：图为空或用户在「钉图太小」里选了否时为 false。
        std::function<bool(const QImage &)> pin;
    };

    explicit CollageWindow(QWidget *parent = nullptr);
    ~CollageWindow() override;

    // 唯一的窗口：没开就新建（不显示）。
    static CollageWindow *instance();
    static CollageWindow *existing();
    // 各入口用：打开窗口并把图加进去。
    static CollageWindow *open_with(const QList<collage::NewImage> &images);

    collage::CollageDocument *document() const { return document_; }
    CollageList *list() const { return list_; }
    CollagePreview *preview() const { return preview_; }
    CollageSettingsPanel *panel() const { return panel_; }
    CollageActionBar *actions() const { return action_bar_; }
    // 标注的工具；第一次标注时才建。
    CollageAnnotator *annotator() const { return annotator_; }
    bool annotating() const { return annotating_; }
    Toolbar *canvas_toolbar() const override;
    CanvasView *canvas_view() const override;
    void update_toolbar_position() override;
    Delivery delivery;

    // 加图：文件夹/文件和剪贴板内容在后台读，已有的图直接加；都会选中新图，读不了的提示出来。
    void add_files(const QStringList &paths);
    void add_mime(const QMimeData *mime, const QString &fallback_name);
    void add_images(const QList<collage::NewImage> &images);
    void add_from_clipboard();
    // 锁定的图层不删。
    void remove_layers(QSet<quint64> ids);
    void remove_selected();
    void undo();
    void redo();
    // 按了删除键。
    void delete_pressed();
    // 生成拼图（连同标注）并交给 output；生成中再点输出被忽略。返回是否开始了。
    bool start_output(Output output);
    bool busy() const { return job_ != nullptr || saving_; }
    // 还有读图、旋转这类后台处理没做完；期间的加图、改图和输出按先后排队。
    bool working() const { return task_running_ || !tasks_.isEmpty(); }
    // 输出能不能用：没有图、画布放不下、太大。reason 给出原因。
    bool output_allowed(Output output, QString *reason = nullptr) const;
    // 窗口默认和最小尺寸超过屏幕可用区域时收到可用区域内。
    void fit_to_screen();
    // 新窗口的位置由系统定，放大后右下会掉出屏幕：显示后挪回所在屏幕的可用区域内。
    void move_into_screen();
    // 有内容，并且和上次复制 / 保存 / 钉图时的样子不同。
    bool has_unsaved_work() const;
    QString last_toast() const { return last_toast_; }
    // 正在显示的确认卡片；已收起、等着销毁的不算。
    CollageCard *card() const;
    bool card_open() const;
    bool confirm_skipped(const QString &key) const;

    // 打开「添加图片」对话框。
    void open_add_dialog();
    // 生成超过 BUSY_DELAY_MS 才出现的卡片（测试里直接调用），和卡片上的「取消」。
    void show_busy_card();
    void cancel_output();
    void show_context_menu(quint64 id, const QPoint &global);
    // 切换模式；自由切回线性会丢掉摆放，先确认。
    void request_mode(collage::Mode mode);
    // 显示绘制工具；没有内容时不响应。
    void request_annotate();
    // 收起绘制工具，画过的标注留在各自的图层里。
    void leave_annotation();
    // 复制这一张图的当前像素。
    void copy_image(quint64 id);
    // 剪贴板历史作候选来源；测试换成自己的。
    collage::HistorySource history = collage::clipboard_history_source();
    // 在后台重新读一遍历史，更新候选图片（剪贴板有新图、窗口显示时调用）。
    void refresh_history();
    // 把候选里的一张加进拼图。
    void add_from_history(qint64 id);
    // 按给的先后加入剪贴板历史里的这些图，在后台读；中途被删掉的跳过并提示。
    void add_history_images(const QList<qint64> &ids);
    // 关窗，没保存的先问。当场关掉返回 true；还在问返回 false，答应关之后才运行 then。
    bool close_then(std::function<void()> then);
    CollageAddPopup *add_popup() const { return add_popup_; }
    // 点「+」：有剪贴板图片时展开候选，没有就直接选文件；再点一次收起。
    void open_add_popup();
    // 选中的图旋转、翻转（一条撤销记录）。
    void transform_selected(collage::Transform transform);
    // 裁切选中的那一张：卡片里调四边，确认后换掉像素。选中不是一张时什么都不做。
    void crop_selected();
    // 选中的图撤回旋转、翻转、裁切，回到导入时的样子。
    void restore_selected_pixels();
    TitleBarPinButton *pin_button() const { return pin_button_; }

signals:
    // 生成并交付完一次输出。
    void output_done(int output);

protected:
    void paintEvent(QPaintEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    struct Job;
    class Shortcuts;
    // 后台处理一件接一件做：start 轮到时在界面线程调用，做完调用 finish。
    using Task = std::function<void(std::function<void()> finish)>;
    void enqueue(Task start);
    void run_next_task();
    void show_wait();
    // 改这些图的像素：小图当场做，大图或前面还有排队的就放后台。
    void edit_pixels(const QSet<quint64> &ids, std::function<QImage(const QImage &)> edit);
    QList<quint64> insert_images(const QList<collage::NewImage> &images);
    // 还能再放多少像素的图。
    qint64 room_left() const;
    void add_content(const collage::MimeContent &content, const QString &fallback_name);
    void mark_added_history();
    void refresh();
    void report_import(const collage::ImportResult &result);
    void toast(const QString &text);
    void on_rejected(int error);
    void on_toggle_pin(bool on);
    void remember_settings() const;
    void apply_remembered_settings();
    void sync_selection_from(const QSet<quint64> &ids);
    void finish_output(quint64 token, Output output, const QImage &image, collage::ComposeError error);
    void deliver(Output output, const QImage &image, const collage::Snapshot &snapshot);
    // 不能用时的原因，能用则为空。
    QString output_block(Output output, const collage::Layout &layout) const;
    void refresh_outputs();
    void show_annotation(bool on);
    QSet<quint64> selected_images() const;
    void set_layers_visible(const QSet<quint64> &ids, bool visible);
    void set_layers_locked(const QSet<quint64> &ids, bool locked);
    // 列表和画布上的选中保持一致，并决定接下来画在哪一层。
    void select_layers(const QSet<quint64> &ids);
    // 定下接着画在哪一层；标注时左栏选中它。
    void choose_drawing_layer();
    void add_drawing_layer();
    void scroll_to_row(quint64 id);

    // 预览算出的状态文字和缩放比例，送到底栏。
    void sync_texts();
    // 生成中或卡片开着时用户加图被拒绝并提示。
    bool can_add_now();
    // on_cancel 在取消按钮、Esc 和点卡片外面时运行。
    void ask(const QString &key, const QString &title, const QString &message, const QString &accept_text, std::function<void()> accept, bool remember = true,
             std::function<void()> on_cancel = {});
    void warn_if_oversize();
    void remember_skip(const QString &key);
    void default_delivery();
    void close_after(Output output);

    collage::CollageDocument *document_;
    CollageList *list_;
    CollagePreview *preview_;
    CollageSettingsPanel *panel_;
    CollageActionBar *action_bar_;
    QHBoxLayout *middle_;
    CollageAddPopup *add_popup_;
    CollageAnnotator *annotator_ = nullptr;
    bool annotating_ = false;
    WaitBar *wait_bar_;
    TitleBarPinButton *pin_button_ = nullptr;
    QPointer<CollageCard> card_;
    QPointer<CollageCard> busy_card_;
    QTimer busy_timer_;
    std::shared_ptr<Job> job_;
    bool saving_ = false;
    QList<Task> tasks_;
    bool task_running_ = false;
    quint64 history_seq_ = 0;
    // 从剪贴板历史加进来的图：图片 id → 历史 id，候选上打勾用。
    QHash<quint64, qint64> history_ids_;
    quint64 token_ = 0;
    int last_count_ = 0;
    // 上次交付出去的样子。
    std::optional<collage::SnapshotMark> delivered_;
    std::unique_ptr<Shortcuts> shortcuts_;
    bool close_confirmed_ = false;
    std::function<void()> after_close_;
    // 窗口没了就立起来，后台正在读的图不再往下读。
    std::shared_ptr<std::atomic<bool>> gone_ = std::make_shared<std::atomic<bool>>(false);
    bool was_oversize_ = false;
    QString last_toast_;
};
}
