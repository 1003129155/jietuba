#pragma once
#include <QLabel>
#include <QPushButton>
#include <QRect>
#include <QWidget>
#include <optional>
#include <utility>
#include <vector>

class QHBoxLayout;
class QVBoxLayout;

// The playback toolbar: the range slider above the playback, what goes into the file, and what to do with it.
namespace jietuba {
class ClickMenuButton;

// Where the pressed keys are shown.
enum class KeyPlace { Hidden, Bottom, Top };

// A slider with trim_start / trim_end handles and a playhead.
class RangeSlider : public QWidget {
    Q_OBJECT
public:
    // Base sizes (pixels at 100%); hit testing uses the same values, so the visible and
    // clickable areas stay aligned at any scale.
    static constexpr int BASE_TRACK_H = 6;
    static constexpr int BASE_HANDLE_W = 10;
    static constexpr int BASE_HANDLE_H = 20;
    static constexpr int BASE_PLAYHEAD_W = 4;
    static constexpr int BASE_HEIGHT = 32;
    static constexpr int BASE_MIN_WIDTH = 200;
    static constexpr int BASE_GRAB_SLACK = 4;
    explicit RangeSlider(QWidget *parent = nullptr);
    // Recomputes the timeline's own size for the current scale.
    void apply_scale();
    // min_span is the least distance between the trim handles.
    void set_range(int total, int min_span = 1);
    // Ignored while the user drags the playhead, which then stays under the mouse.
    void set_playhead(int index);
    int playhead() const { return playhead_; }
    void set_trim(int start, int end);
    int trim_start() const { return trim_start_; }
    int trim_end() const { return trim_end_; }
    std::pair<int, int> get_trim_range() const { return {trim_start_, trim_end_}; }
signals:
    void trim_changed(int start, int end);
    // A click on empty track jumps there; dragging on goes along.
    void seek_requested(int index);
protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
private:
    QRect track_rect() const;
    int index_to_x(int index) const;
    int x_to_index(int x) const;
    QRect handle_rect(int index) const;
    void drag_playhead(int x);
    int total_ = 1;
    int min_span_ = 1;
    int trim_start_ = 0;
    int trim_end_ = 0;
    int playhead_ = 0;
    // "start", "end", "playhead" or empty.
    QString dragging_;
};

// Floating toolbar for playback: trimming, playback control and export.
class PlaybackToolbar : public QWidget {
    Q_OBJECT
public:
    static constexpr int BASE_BTN_W = 34;
    static constexpr int BASE_BTN_H = 30;
    static constexpr int BASE_ICON = 22;
    static constexpr int BASE_HEIGHT = 76;
    // What is played back: a GIF or WebP still to be written, or a video already on disk.
    enum class Kind { Gif, Video };
    explicit PlaybackToolbar(Kind kind = Kind::Gif, QWidget *parent = nullptr);
    void set_toolbar_side(bool below);
    // Recomputes sizes for the current scale; position and trim stay.
    void apply_scale();
    void set_total_frames(int total, int fps = 16, int total_ms = 0, int min_span = 1);
    // Updates the progress and time; current_ms >= 0 shows the real timestamp,
    // otherwise index / fps.
    void set_playhead(int index, std::optional<int> total = std::nullopt, std::optional<int> fps = std::nullopt, int current_ms = -1);
    void set_playing(bool playing);
    std::pair<int, int> get_trim_range() const { return slider_->get_trim_range(); }
    double speed() const;
    bool cursor_shown() const;
    // Sets the switch without a cursor_toggled().
    void set_cursor_shown(bool shown);
    // A video without sound, or recorded without a click, has nothing to switch.
    void set_has_audio(bool has_audio);
    void set_has_clicks(bool has_clicks);
    bool muted() const { return muted_; }
    bool clicks_shown() const;
    // Adds the button for the pressed keys; without any it only says so. No key_place_selected().
    void set_keys(bool any, KeyPlace place);
    KeyPlace key_place() const { return key_place_; }
    // A video is only saved again once something about it was changed.
    void set_changed(bool changed);
    // While a file is written nothing else can be done; saving a video can still be cancelled with the close button.
    void set_saving(bool saving);
    RangeSlider *slider() const { return slider_; }
signals:
    void play_pause();
    void speed_changed(double speed);
    void seek_requested(int index);
    void trim_changed(int start, int end);
    void save_requested();
    void copy_requested();
    void rerecord();
    void close_requested();
    // The cursor display switch.
    void cursor_toggled(bool visible);
    void key_place_selected(jietuba::KeyPlace place);
    // Of a video.
    void muted_toggled(bool muted);
    void clicks_toggled(bool shown);
    void folder_requested();
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    void build_ui();
    // Adds to the row of controls.
    QPushButton *add_button(const QString &svg, const QString &tip);
    void add_separator();
    void on_audio_clicked();
    void show_keys_menu();
    void show_key_place(KeyPlace place);
    // Sets the icon and remembers its SVG: icons are rasterised per size and redrawn on scale changes.
    void set_button_icon(QPushButton *button, const QString &svg);
    static QString fmt(double seconds);
    void on_play_clicked();

    const Kind kind_;
    bool playing_ = false;
    bool muted_ = false;
    bool below_ = true;
    KeyPlace key_place_ = KeyPlace::Hidden;
    int fps_ = 16;
    int total_frames_ = 1;
    int total_ms_ = 0;
    QWidget *container_ = nullptr;
    QVBoxLayout *vbox_ = nullptr;
    // Everything but the close button.
    QWidget *controls_ = nullptr;
    QHBoxLayout *row_ = nullptr;
    QHBoxLayout *controls_row_ = nullptr;
    RangeSlider *slider_ = nullptr;
    QLabel *time_label_ = nullptr;
    ClickMenuButton *speed_label_ = nullptr;
    QPushButton *play_btn_ = nullptr;
    QPushButton *rerecord_btn_ = nullptr;
    QPushButton *cursor_btn_ = nullptr;
    QPushButton *audio_btn_ = nullptr;
    QPushButton *clicks_btn_ = nullptr;
    QPushButton *keys_btn_ = nullptr;
    QPushButton *folder_btn_ = nullptr;
    QPushButton *copy_btn_ = nullptr;
    QPushButton *save_btn_ = nullptr;
    QPushButton *close_btn_ = nullptr;
    std::vector<std::pair<QPushButton *, QString>> button_svgs_;
    std::vector<QWidget *> separators_;
};
}
