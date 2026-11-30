#pragma once
#include "clipboard/ui/theme/themes.h"
#include "core/i18n.h"
#include <QColor>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QRect>
#include <QStringList>
#include <QVector>
#include <QWidget>
#include <functional>
#include <optional>

class QScrollArea;

namespace jietuba::clipboard {
class EmojiImages;

// One titled run of emoji on the page.
struct EmojiSection {
    // "recent", a group name of emoji_groups.json, or "search".
    QString key;
    QString title;
    QStringList emojis;
};

// The category buttons below the grid, the funnel's bar on the emoji page; painted, so they dim as one while a search
// shows its results.
class EmojiCategoryStrip : public QWidget {
    Q_OBJECT
public:
    explicit EmojiCategoryStrip(QWidget *parent = nullptr);
    // icons: SVG paths, tinted to the theme.
    void set_categories(const QStringList &icons, const QStringList &tooltips);
    void set_active(int index);
    int active() const { return active_; }
    void set_dimmed(bool dimmed);
    bool dimmed() const { return dimmed_; }
    void set_theme(const Theme &theme, const QColor &ground);
    void apply_scale();
    QRect button_rect(int index) const;
    QSize sizeHint() const override;

signals:
    void category_clicked(int index);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool event(QEvent *event) override;

private:
    int index_at(const QPoint &pos) const;
    QStringList icons_, tooltips_;
    int active_ = 0;
    int hovered_ = -1;
    bool dimmed_ = false;
    Theme theme_;
    QColor ground_;
};

// The emoji in titled sections of equal cells. Only the rows in view are painted, from images drawn ahead by
// EmojiImages; a cell whose image is not ready yet shows a dot and asks for it first.
class EmojiGrid : public QWidget {
    Q_OBJECT
public:
    explicit EmojiGrid(QWidget *parent = nullptr);
    void set_sections(QList<EmojiSection> sections);
    const QList<EmojiSection> &sections() const { return sections_; }
    void set_images(EmojiImages *images) { images_ = images; }
    // The tooltip of a cell.
    void set_name_source(std::function<QString(const QString &)> name_of) { name_of_ = std::move(name_of); }
    // Shown in place of the grid when it has no sections.
    void set_empty_text(const QString &text);
    // Room kept below the last section's title, the view's height, so a jump to it brings its title to the top.
    void set_tail_space(int height);
    // ground: the list's background, which the grid paints under the cells.
    void set_theme(const Theme &theme, const QColor &ground);
    void apply_scale();
    int count() const { return static_cast<int>(cells_.size()); }
    QString emoji_at(int index) const;
    QRect cell_rect(int index) const;
    // -1 when no cell is there.
    int index_at(const QPoint &pos) const;
    int section_top(int section) const;
    // The section whose rows contain y, or the last one above it.
    int section_at(int y) const;
    // The cell's section and its place in it; {-1, -1} for none.
    std::pair<int, int> position_of(int index) const;
    // -1 when there is no such cell.
    int index_of(int section, int offset) const;
    // No cursor: the grid has not been entered from the keyboard.
    std::optional<int> cursor() const { return cursor_; }
    // The cursor's row counted over every section; -1 without a cursor.
    int cursor_row() const { return cursor_ ? cells_[*cursor_].row : -1; }
    void set_cursor(std::optional<int> index);
    // Moves the cursor a cell left or right, through the rows, or a row up or down to the nearest cell.
    void move_cursor(int dx, int dy);
    int columns() const { return columns_; }
    int heightForWidth(int width) const override;
    QSize sizeHint() const override;

signals:
    void activated(const QString &emoji);
    // The keyboard cursor moved to this cell; the page scrolls it into view.
    void cursor_moved(const QRect &rect);
    // A paint finished with these emoji still not drawn.
    void painted_without(const QStringList &emojis);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool event(QEvent *event) override;

private:
    struct Cell {
        QString emoji;
        QRect rect;
        int row = 0;
        int section = 0;
        int offset = 0;
    };
    static int columns_for(int width);
    // Lays the sections out for this width; returns the height they take.
    int layout_for(int width, QVector<Cell> *cells, QVector<int> *section_tops, QVector<QVector<int>> *rows) const;
    void relayout();
    void update_cell(int index);
    QList<EmojiSection> sections_;
    QVector<Cell> cells_;
    QVector<int> section_tops_;
    QVector<QVector<int>> rows_;
    int columns_ = 1;
    int hovered_ = -1;
    int pressed_ = -1;
    int tail_space_ = 0;
    std::optional<int> cursor_;
    QString empty_text_;
    std::function<QString(const QString &)> name_of_;
    Theme theme_;
    QColor ground_;
    EmojiImages *images_ = nullptr;
};

// The emoji page of the clipboard window: the category strip over one scrolling grid of every group, with
// Recently Used first. The window's search box searches it by name and keyword in the interface language
// and English. Until the grid is entered with Down, left and right are not its own, so they keep switching
// groups as they do over the list.
class EmojiPage : public QWidget {
    Q_OBJECT
public:
    static QString tr_text(const char *text) { return i18n_tr(text, "EmojiPage"); }
    static constexpr int MAX_RECENT = 24;
    explicit EmojiPage(const Theme &theme, QWidget *parent = nullptr);

    void set_theme(const Theme &theme, int opacity);
    void apply_scale();
    void retranslate();
    void set_query(const QString &query);
    QString query() const { return query_; }
    QStringList recents() const { return recents_; }
    void set_recents(const QStringList &recents);
    // Moves the emoji to the front of Recently Used; the keyboard cursor stays on the emoji it was on.
    void add_recent(const QString &emoji);
    // Up and down in the search box move into the grid; other keys stay with the box.
    void set_search_input(QWidget *search_input);
    // Down enters the grid, then the arrows move the cursor and Up from the top row leaves it; Enter pastes
    // the cursor's emoji, or a search's first result. False for keys the page leaves to the window, among
    // them left and right before the grid is entered.
    bool handle_key(int key, bool auto_repeat = false);
    // Takes the cursor away; false when there was none.
    bool leave_grid();
    // The cursor's emoji, or the first one when there is no cursor.
    void activate_cursor();
    void focus_grid();
    // Scrolls to a category of the strip, leaving a search first.
    void jump_to(int category);
    // Drops the drawn emoji; they are drawn again when the page next shows.
    void release_images();
    // Draws Recently Used while the page is still hidden.
    void warm_up();
    // The funnel shows and hides the category strip.
    void set_strip_open(bool open);
    // "recent" then the group names, in strip order.
    const QStringList &category_keys() const { return category_keys_; }

    EmojiCategoryStrip *strip = nullptr;
    EmojiGrid *grid = nullptr;
    QScrollArea *scroll = nullptr;
    EmojiImages *images = nullptr;

signals:
    void emoji_activated(const QString &emoji);
    void clear_search_requested();
    // Text typed while the grid has focus, for the search box.
    void text_typed(const QString &text);
    // Left or right before the grid is entered.
    void switch_group_requested(int delta);

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    void rebuild();
    void fit_grid();
    void sync_active_category();
    void draw_ahead();
    QString name_of(const QString &emoji) const;
    QStringList category_keys_;
    QHash<QString, QStringList> groups_;
    QStringList recents_;
    QString query_;
    QString language_;
    QPointer<QWidget> search_input_;
    Theme theme_;
    int opacity_ = 0;
    bool draw_ahead_pending_ = false;
};
}
