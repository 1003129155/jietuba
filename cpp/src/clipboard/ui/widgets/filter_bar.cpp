#include "clipboard/ui/widgets/filter_bar.h"
#include "clipboard/core/line_icons.h"
#include "clipboard/core/models.h"
#include "clipboard/ui/theme/theme_styles.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ui/fluent_lite/theme.h"
#include "ui/motion.h"
#include <QActionGroup>
#include <QButtonGroup>
#include <QCalendarWidget>
#include <QDateEdit>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QScreen>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <algorithm>
#include <array>

namespace jietuba::clipboard {
namespace {
constexpr int POPUP_RADIUS = 8;
// Of the period button: the space at its ends, between its parts, and the chevron's width.
constexpr int PADDING = 6;
constexpr int GAP = 5;
constexpr int CHEVRON = 7;
// A line icon's glyph fills two thirds of its box. The period button gives the box less room than it has, and the rest
// lies over the space on both sides.
constexpr int LINE_ICON = 20;
constexpr int ICON_ROOM = 16;
const QString DATE_FORMAT = QStringLiteral("yyyy/MM/dd");

QString tr_text(const char *text) { return i18n_tr(text, "ClipboardWindow"); }

struct TypeEntry {
    // See FilterRule::kind; empty for every type.
    QString kind;
    const char *name;
    const char *icon;
};

const std::array<TypeEntry, 7> &type_entries() {
    static const std::array<TypeEntry, 7> entries{{{QString(), "All", "apps"},
                                                   {"text", "Text", "text"},
                                                   {SUB_KIND_URL, "Link", "link"},
                                                   {SUB_KIND_COLOR, "Color", "palette"},
                                                   {SUB_KIND_PATH, "Path", "folder"},
                                                   {"image", "Image", "image"},
                                                   {"file", "File", "file"}}};
    return entries;
}

QString period_name(FilterBar::Period period) {
    switch (period) {
    case FilterBar::Period::All: return tr_text("All time");
    case FilterBar::Period::Today: return tr_text("Today");
    case FilterBar::Period::Week: return tr_text("Last 7 days");
    case FilterBar::Period::Month: return tr_text("Last 30 days");
    case FilterBar::Period::Custom: return tr_text("Custom range…");
    }
    return {};
}

QString joined(const DateRange &range, const QString &format) {
    if (range.first == range.second) return range.first.toString(format);
    return range.first.toString(format) + QString::fromUtf8(" – ") + range.second.toString(format);
}

QLocale date_locale() {
    const QString code = I18nManager::get_current_language();
    if (code == "ja") return QLocale(QLocale::Japanese, QLocale::Japan);
    if (code == "ko") return QLocale(QLocale::Korean, QLocale::SouthKorea);
    if (code == "ru") return QLocale(QLocale::Russian, QLocale::Russia);
    if (code == "en") return QLocale(QLocale::English, QLocale::UnitedStates);
    if (code == "zh_TW") return QLocale(QLocale::Chinese, QLocale::Taiwan);
    return QLocale(QLocale::Chinese, QLocale::China);
}

// Above the anchor, below it when the screen has no room there.
QPoint place_above(const QRect &anchor, const QSize &size) {
    const int gap = scaled(6);
    QPoint at(anchor.left(), anchor.top() - gap - size.height());
    QScreen *screen = QGuiApplication::screenAt(anchor.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return at;
    const QRect available = screen->availableGeometry();
    if (at.y() < available.top()) at.setY(anchor.bottom() + 1 + gap);
    at.setX(std::clamp(at.x(), available.left(), std::max(available.left(), available.right() + 1 - size.width())));
    return at;
}
}

// ==================== The period button ====================

void TimeFilterButton::set_colors(const QColor &text, const QColor &chevron) {
    text_color_ = text;
    chevron_color_ = chevron;
    updateGeometry();
    update();
}

QSize TimeFilterButton::sizeHint() const {
    ensurePolished();
    const int text_width = fontMetrics().horizontalAdvance(text());
    return {2 * scaled(PADDING) + scaled(ICON_ROOM) + 2 * scaled(GAP) + text_width + scaled(CHEVRON), scaled(26)};
}

void TimeFilterButton::paintEvent(QPaintEvent *) {
    QStylePainter painter(this);
    // The style draws the ground only: it would set the text right against the icon.
    QStyleOptionToolButton option;
    initStyleOption(&option);
    option.text.clear();
    option.icon = QIcon();
    painter.drawComplexControl(QStyle::CC_ToolButton, option);
    const QSize icon_size = iconSize();
    const int room = scaled(ICON_ROOM);
    icon().paint(&painter, QRect(QPoint(scaled(PADDING) + (room - icon_size.width()) / 2, (height() - icon_size.height()) / 2), icon_size));
    const int left = scaled(PADDING) + room + scaled(GAP);
    painter.setPen(text_color_);
    painter.drawText(QRect(left, 0, width() - left, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(chevron_color_, scaled_f(1.3), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const double arm = scaled_f(3);
    const QPointF tip(width() - scaled(PADDING) - scaled_f(CHEVRON) / 2, height() / 2.0 + arm / 2);
    painter.drawPolyline(QList<QPointF>{tip + QPointF(-arm, -arm), tip, tip + QPointF(arm, -arm)});
}

// ==================== The custom dates ====================

DateRangePopup::DateRangePopup(const DateRange &range, const Theme &theme, QWidget *parent)
    : QFrame(parent, Qt::Popup | Qt::FramelessWindowHint), theme_(theme) {
    setAttribute(Qt::WA_DeleteOnClose);
    setProperty(motion::POPUP_FADE_PROPERTY, true);
    const ThemeStyleGenerator generator(theme);
    const QLocale locale = date_locale();
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(scaled(10), scaled(10), scaled(10), scaled(10));
    layout->setSpacing(scaled(6));
    const auto add_edit = [&](const QDate &date, const QString &tip) {
        auto *edit = new QDateEdit(date, this);
        edit->setCalendarPopup(true);
        edit->setDisplayFormat(DATE_FORMAT);
        // A typed date counts once it is finished, not at each digit.
        edit->setKeyboardTracking(false);
        edit->setLocale(locale);
        edit->setToolTip(tip);
        edit->setFixedSize(scaled(108), scaled(28));
        edit->setStyleSheet(generator.generate_time_filter_date_edit_style());
        QCalendarWidget *calendar = edit->calendarWidget();
        calendar->setLocale(locale);
        // The columns are too narrow for the short names of some languages.
        calendar->setHorizontalHeaderFormat(QCalendarWidget::SingleLetterDayNames);
        calendar->setStyleSheet(generator.generate_time_filter_calendar_style());
        // The style's own arrows are black on every theme.
        for (const auto &[name, icon] : {std::pair("qt_calendar_prevmonth", "chevron_left.svg"), std::pair("qt_calendar_nextmonth", "chevron_right.svg")})
            if (auto *button = calendar->findChild<QToolButton *>(name)) button->setIcon(tinted_icon(ResourceManager::get_icon_path(icon), theme.colors.text_secondary));
        layout->addWidget(edit);
        return edit;
    };
    start_edit = add_edit(range.first, tr_text("Start date"));
    auto *dash = new QLabel(QString::fromUtf8("–"), this);
    set_own_style(dash, QString("background: transparent; border: none; color: %1; font-size: %2px;").arg(theme.colors.text_secondary).arg(scaled(12)));
    layout->addWidget(dash);
    end_edit = add_edit(range.second, tr_text("End date"));
    const auto follow = [this](QDateEdit *other, const QDate &date, bool passed) {
        if (passed) {
            const QSignalBlocker blocker(other);
            other->setDate(date);
        }
        emit range_changed();
    };
    connect(start_edit, &QDateEdit::dateChanged, this, [this, follow](const QDate &date) { follow(end_edit, date, date > end_edit->date()); });
    connect(end_edit, &QDateEdit::dateChanged, this, [this, follow](const QDate &date) { follow(start_edit, date, date < start_edit->date()); });
}

DateRange DateRangePopup::range() const { return {start_edit->date(), end_edit->date()}; }

void DateRangePopup::popup_at(const QRect &anchor) {
    adjustSize();
    move(place_above(anchor, size()));
    show();
}

void DateRangePopup::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        close();
        return;
    }
    QFrame::keyPressEvent(event);
}

void DateRangePopup::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(theme_.colors.border_primary), 1));
    painter.setBrush(QColor(theme_.colors.bg_primary));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), POPUP_RADIUS, POPUP_RADIUS);
}

// ==================== The bar ====================

FilterBar::FilterBar(QWidget *parent) : QWidget(parent) {
    setObjectName(BAR_OBJECT_NAME);
    setAttribute(Qt::WA_StyledBackground, true);
    layout_ = new QHBoxLayout(this);
    type_group_ = new QButtonGroup(this);
    for (int index = 0; index < static_cast<int>(type_entries().size()); ++index) {
        auto *button = new QToolButton;
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        type_group_->addButton(button, index);
        layout_->addWidget(button);
        type_buttons << button;
    }
    connect(type_group_, &QButtonGroup::idClicked, this, [this](int index) {
        if (index == type_index_) return;
        type_index_ = index;
        refresh_types();
        emit kind_picked(type_entries()[index].kind);
    });

    separator_ = new QFrame;
    layout_->addWidget(separator_);

    time_button = new TimeFilterButton;
    time_button->setCursor(Qt::PointingHandCursor);
    time_button->setFocusPolicy(Qt::NoFocus);
    connect(time_button, &QToolButton::clicked, this, &FilterBar::show_time_menu);
    layout_->addWidget(time_button);
    layout_->addStretch(1);

    clear_button = new QToolButton;
    clear_button->setCursor(Qt::PointingHandCursor);
    clear_button->setFocusPolicy(Qt::NoFocus);
    clear_button->hide();
    connect(clear_button, &QToolButton::clicked, this, &FilterBar::clear_requested);
    layout_->addWidget(clear_button);
    retranslate();
}

void FilterBar::apply_style(const Theme &theme) {
    theme_ = theme;
    const ThemeStyleGenerator generator(theme);
    setFixedHeight(scaled(36));
    layout_->setContentsMargins(scaled(8), scaled(4), scaled(4), scaled(4));
    layout_->setSpacing(scaled(2));
    const QSize icon(scaled(LINE_ICON), scaled(LINE_ICON));
    for (QToolButton *button : type_buttons) {
        button->setFixedSize(scaled(26), scaled(26));
        button->setIconSize(icon);
    }
    separator_->setFixedSize(scaled(6) + 1, scaled(14));
    set_own_style(separator_, QString("border: none; background: %1; margin: 0px %2px;").arg(generator.divider_color()).arg(scaled(3)));
    time_button->setFixedHeight(scaled(26));
    time_button->setIconSize(icon);
    clear_button->setFixedSize(scaled(24), scaled(24));
    clear_button->setIconSize(QSize(scaled(12), scaled(12)));
    clear_button->setIcon(tinted_icon(FluentIcon::Cancel, theme.colors.text_primary));
    clear_button->setStyleSheet(generator.generate_filter_btn_style(false));
    refresh_types();
    refresh_time_button();
}

void FilterBar::retranslate() {
    clear_button->setToolTip(tr_text("Clear filters"));
    clear_button->setAccessibleName(clear_button->toolTip());
    refresh_types();
    refresh_time_button();
}

void FilterBar::reset() {
    type_index_ = 0;
    period_ = Period::All;
    retranslate();
}

void FilterBar::set_fixed_kind(const std::optional<QString> &kind) {
    if (kind == fixed_kind_) return;
    fixed_kind_ = kind;
    refresh_types();
}

bool FilterBar::filtering() const { return period_ != Period::All || (type_index_ != 0 && !fixed_kind_); }

void FilterBar::refresh_types() {
    const auto &entries = type_entries();
    const ThemeStyleGenerator generator(theme_);
    int shown = type_index_;
    if (fixed_kind_) {
        const auto found = std::find_if(entries.begin(), entries.end(), [this](const TypeEntry &entry) { return entry.kind == *fixed_kind_; });
        shown = found == entries.end() ? 0 : static_cast<int>(found - entries.begin());
    }
    for (int index = 0; index < type_buttons.size(); ++index) {
        QToolButton *button = type_buttons[index];
        const QString name = tr_text(entries[index].name);
        button->setChecked(index == shown);
        button->setEnabled(!fixed_kind_);
        const bool filters = index == shown && index != 0 && !fixed_kind_;
        button->setStyleSheet(generator.generate_filter_btn_style(filters));
        button->setIcon(tinted_icon(line_icon_path(line_icon(entries[index].icon)), filters ? FILLED_INK : theme_.colors.text_secondary));
        button->setAccessibleName(name);
        button->setToolTip(fixed_kind_ ? tr_text("Fixed by this filter group") : name);
    }
    refresh_clear_button();
}

void FilterBar::set_period(Period period) {
    // The custom dates start from what was picked before, or the last week.
    if (period == Period::Custom && period_ != Period::Custom) custom_ = date_range().value_or(DateRange{today().addDays(-6), today()});
    period_ = period;
    refresh_time_button();
    emit period_picked();
}

std::optional<DateRange> FilterBar::date_range() const {
    const QDate now = today();
    switch (period_) {
    case Period::All: return std::nullopt;
    case Period::Today: return DateRange{now, now};
    case Period::Week: return DateRange{now.addDays(-6), now};
    case Period::Month: return DateRange{now.addDays(-29), now};
    case Period::Custom: return custom_;
    }
    return std::nullopt;
}

void FilterBar::refresh_time_button() {
    const bool custom = period_ == Period::Custom;
    // Without the year, which the bar has no room for; the tooltip has the full dates.
    time_button->setText(custom ? joined(custom_, "MM/dd") : period_name(period_));
    time_button->setToolTip(custom ? joined(custom_, DATE_FORMAT) : tr_text("Time range"));
    const bool filters = period_ != Period::All;
    const auto &colors = theme_.colors;
    time_button->setStyleSheet(ThemeStyleGenerator(theme_).generate_time_filter_button_style(filters));
    time_button->setIcon(tinted_icon(line_icon_path(line_icon("calendar")), filters ? FILLED_INK : colors.text_secondary));
    time_button->set_colors(filters ? FILLED_INK : colors.text_primary, filters ? FILLED_INK : colors.text_secondary);
    refresh_clear_button();
}

void FilterBar::refresh_clear_button() {
    int needed = layout_->sizeHint().width();
    if (clear_button->isHidden()) needed += layout_->spacing() + clear_button->width();
    clear_button->setVisible(filtering() && needed <= width());
}

void FilterBar::show_time_menu() {
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->setStyleSheet(ThemeStyleGenerator(theme_).generate_menu_style());
    auto *group = new QActionGroup(menu);
    for (const Period period : {Period::All, Period::Today, Period::Week, Period::Month, Period::Custom}) {
        if (period == Period::Custom) menu->addSeparator();
        QAction *action = menu->addAction(period_name(period));
        action->setCheckable(true);
        action->setChecked(period == period_);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, period] {
            set_period(period);
            // Queued: the menu has to be gone before the next popup opens.
            if (period == Period::Custom) QMetaObject::invokeMethod(this, &FilterBar::open_date_popup, Qt::QueuedConnection);
        });
    }
    menu->popup(place_above(QRect(time_button->mapToGlobal(QPoint(0, 0)), time_button->size()), menu->sizeHint()));
}

void FilterBar::open_date_popup() {
    if (!isVisible() || date_popup_) return;
    date_popup_ = new DateRangePopup(custom_, theme_, this);
    connect(date_popup_, &DateRangePopup::range_changed, this, [this] {
        custom_ = date_popup_->range();
        refresh_time_button();
        emit period_picked();
    });
    date_popup_->popup_at(QRect(time_button->mapToGlobal(QPoint(0, 0)), time_button->size()));
}

void FilterBar::hideEvent(QHideEvent *event) {
    if (date_popup_) date_popup_->close();
    QWidget::hideEvent(event);
}

void FilterBar::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    refresh_clear_button();
}
}
