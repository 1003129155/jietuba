#pragma once
#include "clipboard/ui/theme/themes.h"
#include <QDate>
#include <QFrame>
#include <QPointer>
#include <QToolButton>
#include <functional>
#include <optional>
#include <utility>

class QButtonGroup;
class QDateEdit;
class QHBoxLayout;

namespace jietuba::clipboard {
// First and last day, both included.
using DateRange = std::pair<QDate, QDate>;

// The calendar, the period's name and a chevron.
class TimeFilterButton : public QToolButton {
    Q_OBJECT
public:
    using QToolButton::QToolButton;
    void set_colors(const QColor &text, const QColor &chevron);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QColor text_color_, chevron_color_;
};

// Two dates, applied as they are picked. Moving one past the other takes the other along, so the range is always valid.
class DateRangePopup : public QFrame {
    Q_OBJECT
public:
    DateRangePopup(const DateRange &range, const Theme &theme, QWidget *parent);
    // Above anchor (global), left edges aligned; below it when the screen has no room above.
    void popup_at(const QRect &anchor);
    DateRange range() const;

    QDateEdit *start_edit = nullptr;
    QDateEdit *end_edit = nullptr;

signals:
    void range_changed();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    Theme theme_;
};

// The bar the funnel opens under the list: one button per content type, the period, and a clear button while something
// is filtered. What filters is filled with the accent, so an open bar never looks like a filtered list.
class FilterBar : public QWidget {
    Q_OBJECT
public:
    enum class Period { All, Today, Week, Month, Custom };

    explicit FilterBar(QWidget *parent = nullptr);
    // Colours from the theme, sizes from the toolbar and panel scale.
    void apply_style(const Theme &theme);
    void retranslate();
    // Back to every type and all time, without signals.
    void reset();
    // The kind a filter group is made of: shown picked and locked. Without one the user's own choice is back.
    void set_fixed_kind(const std::optional<QString> &kind);
    void set_period(Period period);
    Period period() const { return period_; }
    // Whether the user narrowed the list here. The kind a filter group is made of does not count.
    bool filtering() const;
    // What the period covers as of today; empty for all time.
    std::optional<DateRange> date_range() const;
    // The custom dates while they are open.
    DateRangePopup *date_popup() const { return date_popup_; }

    // In the order of the types: every type, text, link, color, path, image, file.
    QList<QToolButton *> type_buttons;
    TimeFilterButton *time_button = nullptr;
    // Hidden without a filter, and where the bar has no room for it: the funnel clears as well.
    QToolButton *clear_button = nullptr;
    std::function<QDate()> today = [] { return QDate::currentDate(); };

signals:
    // The kind as FilterRule::kind has it; empty for every type.
    void kind_picked(const QString &kind);
    void period_picked();
    void clear_requested();

protected:
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void refresh_types();
    void refresh_time_button();
    void refresh_clear_button();
    void show_time_menu();
    void open_date_popup();

    Theme theme_;
    QButtonGroup *type_group_ = nullptr;
    QFrame *separator_ = nullptr;
    QHBoxLayout *layout_ = nullptr;
    int type_index_ = 0;
    std::optional<QString> fixed_kind_;
    Period period_ = Period::All;
    DateRange custom_;
    QPointer<DateRangePopup> date_popup_;
};
}
