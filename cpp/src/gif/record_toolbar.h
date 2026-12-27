#pragma once
#include "gif/cameras.h"
#include "gif/microphones.h"
#include "tools/drawing_panel_host.h"
#include <QColor>
#include <QFont>
#include <QMap>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QWidget>
#include <functional>
#include <optional>
#include <vector>

class QAction;
class QDialog;
class QHBoxLayout;
class QLabel;
class QMenu;
class QPushButton;

// The recording toolbar: frame rate, record, pause, drawing tools, undo / redo, drag and close.
// It shows the recording session and asks it for things; how far a recording is and what it is made with live there.
// Drawing tool buttons sit on the toolbar itself; a click opens that tool's settings panel.
namespace jietuba {
class ClickMenuButton;
class RecordingSettings;
class ToolSettingsManager;
struct RecordingOptions;
struct RecordingStatus;

class RecordToolbar : public QWidget, public DrawingPanelHost {
    Q_OBJECT
public:
    // The capture toolbar's height and visible button cell (its 38 x 40 cell less the 3 px inset).
    static constexpr int BASE_HEIGHT = 40;
    static constexpr int BASE_BTN_W = 32;
    static constexpr int BASE_BTN_H = 34;
    static constexpr int BASE_ICON = 24;
    static constexpr int BASE_SEP_HEIGHT = 24;
    static constexpr int BASE_HANDLE_WIDTH = 28;
    static constexpr int BASE_HANDLE_ICON = 18;
    // Of a microphone's name in the menu.
    static constexpr int MAX_NAME_WIDTH = 260;
    // Without settings the toolbar reads and saves its own.
    explicit RecordToolbar(RecordingSettings *settings = nullptr, QWidget *parent = nullptr);
    ~RecordToolbar() override;

    // Recomputes the toolbar and panel sizes; recording state and tool choice stay.
    void apply_scale();
    // The recording rectangle, for panel placement.
    void set_record_rect(const QRect &rect);
    // Leaves the window (the toolbar, a panel, menu or dialog of it) out of screen capture while
    // it is over the recording area and the setting is on; checked again as it shows and moves.
    void track_capture_exclusion(QWidget *window);
    // Whether the toolbar sits below the recording area; settings panels reuse it.
    void set_toolbar_side(bool below);
    // Repositions every visible panel (after the window moves).
    void reposition_panels();
    // The toolbar, its settings panels, or a menu or dialog of them.
    bool owns_window(const QWidget *window) const;
    // The tallest settings panel plus its gap, reserved when placing the toolbar.
    int get_max_panel_height() const;
    // External highlight (for example when Esc leaves drawing).
    void highlight_tool(const std::optional<QString> &tool_id);
    // Selects a tool as its button does, without toggling; "cursor" leaves drawing. False for a
    // tool the toolbar does not have.
    bool select_tool(const QString &tool_id);
    QWidget *ensure_panel_for_tool(const QString &tool_id) override { return panel_map_.value(tool_id); }
    void show_panel_for_tool(const QString &tool_id) override;
    // Puts the toolbar and its open windows back above the drawing layer, which covers them when they are inside the area.
    void raise_with_panels();
    // Only the selected tool's panel shows: another tool's, or none for "cursor", hides them all.
    void restore_active_tool_state(const QString &tool_id, const ToolContext *ctx = nullptr, QGraphicsScene *scene = nullptr) override;
    void set_elapsed(double seconds);
    // Texts, icons and which controls work, all from the session's state.
    void show_session(const RecordingStatus &status);
    void show_video_copied();
    // While recording: how loud the microphone was since the last call (0 to 1), and whether it is connected.
    void show_microphone(double level, bool connected);
    // That the keys typed in an administrator program are not recorded, and what helps, next to the toolbar.
    void tell_admin_in_front();
    // The camera over the recording area; an empty one for none.
    void show_camera(const Camera &camera);
    const RecordingSettings &settings() const { return *settings_; }
    // Hides the toolbar and every panel.
    void hide();
    // Replaced in tests, which must not open a real microphone.
    std::function<std::vector<Microphone>()> list_microphones = connected_microphones;
    std::function<std::vector<Camera>()> list_cameras = connected_cameras;
    std::function<void(const Microphone &, QObject *, std::function<void(const QString &, const QString &)>)> probe = probe_microphone;

signals:
    void record_clicked();
    void pause_clicked();
    // An empty one for none.
    void camera_selected(const Camera &camera);
    // Its shape or mirroring has changed in the settings.
    void camera_look_changed();
    // One of the menus of choices, after what was chosen has been told.
    void menu_closed();
    void move_requested(const QPoint &delta);
    void drag_ended();
    void close_requested();
    void video_open_requested();
    void video_folder_requested();
    void video_copy_requested();
    void video_rerecord_requested();
    void tool_selected(const QString &tool_id);
    void undo_requested();
    void redo_requested();
    void color_changed(const QColor &color);
    void width_changed(int width);
    // 0-255.
    void opacity_changed(int opacity);
    // Leave drawing (back to pass-through).
    void deactivate_requested();
    // single / double / bar.
    void arrow_style_changed(const QString &style);
    // solid / dashed / dashed_dense.
    void line_style_changed(const QString &style);
    void font_changed(const QFont &font);
    void background_changed(bool enabled, const QColor &color, int opacity);
    void outline_changed(bool enabled, const QColor &color, double width);
    // The colour's alpha is the opacity.
    void shadow_changed(bool enabled, const QColor &color);
    void number_next_changed(int value);
    void number_style_changed(const QString &style);
protected:
    void paintEvent(QPaintEvent *event) override;
    void reposition_panel(QWidget *panel) override { position_panel(panel); }
    bool eventFilter(QObject *watched, QEvent *event) override;
private:
    QString time_label_qss() const;
    std::vector<QWidget *> unique_panels() const;
    // Sets the icon and remembers its SVG: icons are rasterised per size and redrawn on scale changes.
    void set_button_icon(QPushButton *button, const QString &svg);
    void update_capture_exclusion(QWidget *window);
    void apply_scale_sizes();
    void fit_contents();
    void build_ui();
    // The drawing tools' settings panels, shared with the screenshot UI.
    void init_settings_panels();
    void on_arrow_style_changed(const QString &style);
    void on_arrow_draw_mode_changed(const QString &mode);
    void on_line_style_changed(const QString &style);
    void on_draw_mode_changed(const QString &mode);
    void on_text_font_changed(const QFont &font);
    void on_text_background_changed(bool enabled, const QColor &color, int opacity);
    void on_text_outline_changed(bool enabled, const QColor &color, double width);
    void on_text_shadow_changed(bool enabled, const QColor &color);
    // Places the panel away from the drawing area: below the toolbar when the toolbar is
    // below the recording area, above when above; flips when the preferred side does not fit.
    void position_panel(QWidget *panel);
    void hide_all_panels();
    void on_tool_clicked(const QString &tool_id);
    void update_tool_checked();
    void close_option_menu();
    void popup_options(QMenu *menu, QWidget *anchor);
    void show_delay_menu();
    void show_audio_menu();
    void show_microphone_menu();
    void show_camera_menu();
    void show_keys_menu();
    // An entry named after a device, shortened to fit.
    QAction *add_device(QMenu *menu, const QString &name, bool checked);
    // The icon without a recording: on or off.
    void show_microphone_choice();
    void select_microphone(const Microphone &microphone);
    // A line of the menu with a slider for one of the volumes.
    void add_volume(QMenu *menu, int RecordingOptions::*volume, bool enabled);
    void refresh_recording_options();
    // value is a VideoQuality, or invalid to ask for a bitrate.
    void on_quality_selected(const QVariant &value);
    // Asks for one number from low to high in a dialog of the toolbar's.
    void ask_number(const QString &title, double value, double low, double high, int decimals, const QString &unit, std::function<void(double)> accepted);
    void on_fps_selected(const QVariant &fps);

    // As last shown: nothing recorded or asked for, and the time running.
    bool idle_ = true;
    bool timing_ = false;
    std::optional<QPoint> drag_pos_;
    std::optional<QString> current_tool_;
    std::vector<std::pair<QString, QPushButton *>> tool_buttons_;
    QRect record_rect_;
    std::vector<QPointer<QWidget>> capture_tracked_;
    bool toolbar_below_record_rect_ = true;
    ToolSettingsManager *config_;
    RecordingSettings *settings_;
    QPointer<QDialog> number_dialog_;
    QPointer<QMenu> option_menu_;
    QMap<QString, QWidget *> panel_map_;

    QWidget *container_ = nullptr;
    QWidget *result_container_ = nullptr;
    QHBoxLayout *row_layout_ = nullptr;
    QHBoxLayout *result_layout_ = nullptr;
    std::vector<std::pair<QPushButton *, QString>> button_svgs_;
    std::vector<QWidget *> separators_;
    QPushButton *time_label_ = nullptr;
    ClickMenuButton *mode_btn_ = nullptr;
    ClickMenuButton *fps_btn_ = nullptr;
    ClickMenuButton *quality_btn_ = nullptr;
    QPushButton *record_btn_ = nullptr;
    QPushButton *pause_btn_ = nullptr;
    QPushButton *audio_btn_ = nullptr;
    QPushButton *microphone_btn_ = nullptr;
    // As shown on the button; falls slowly.
    double microphone_level_ = 0;
    QPushButton *camera_btn_ = nullptr;
    Camera camera_;
    QPushButton *keys_btn_ = nullptr;
    QPushButton *cursor_btn_ = nullptr;
    QPushButton *undo_btn_ = nullptr;
    QPushButton *redo_btn_ = nullptr;
    QLabel *move_handle_ = nullptr;
    QPushButton *close_btn_ = nullptr;
    QLabel *result_label_ = nullptr;
    std::vector<QPushButton *> result_buttons_;
};
}
