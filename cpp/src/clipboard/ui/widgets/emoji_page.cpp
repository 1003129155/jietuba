#include "clipboard/ui/widgets/emoji_page.h"
#include "clipboard/ui/resources/emoji_data.h"
#include "clipboard/ui/theme/theme_styles.h"
#include "clipboard/ui/widgets/emoji_images.h"
#include "core/i18n.h"
#include "core/resource_manager.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/theme.h"
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdlib>

namespace jietuba::clipboard {
namespace {
// Sizes at 100%; pixels follow the toolbar and panel scale.
// The strip matches the time filter bar it stands in for: 36 high with a line along the top.
constexpr int STRIP_HEIGHT = 36;
constexpr int STRIP_BUTTON_W = 34;
constexpr int STRIP_BUTTON_H = 28;
constexpr int STRIP_SPACING = 4;
constexpr int STRIP_MARGIN_X = 8;
constexpr int STRIP_ICON_PX = 17;
constexpr int STRIP_UNDERLINE_INSET = 10;
constexpr int STRIP_UNDERLINE = 3;
constexpr int GRID_MARGIN_X = 6;
constexpr int GRID_TOP = 2;
constexpr int GRID_BOTTOM = 8;
constexpr int HEADER_H = 24;
constexpr int CELL_H = 34;
constexpr int CELL_MIN_W = 34;
constexpr int EMOJI_PX = 22;
// The drawn image around a glyph, a little larger than its pixel size.
constexpr int IMAGE_SIDE = 28;
constexpr int PLACEHOLDER_RADIUS = 3;
constexpr int HEADER_PX = 12;
constexpr int RADIUS = 6;
constexpr const char *RECENT = "recent";
constexpr const char *SEARCH = "search";

QString category_title(const QString &key) {
    if (key == QLatin1String(RECENT)) return EmojiPage::tr_text("Recently Used");
    if (key == "Smileys & Emotion") return EmojiPage::tr_text("Smileys & Emotion");
    if (key == "People & Body") return EmojiPage::tr_text("People & Body");
    if (key == "Animals & Nature") return EmojiPage::tr_text("Animals & Nature");
    if (key == "Food & Drink") return EmojiPage::tr_text("Food & Drink");
    if (key == "Travel & Places") return EmojiPage::tr_text("Travel & Places");
    if (key == "Activities") return EmojiPage::tr_text("Activities");
    if (key == "Objects") return EmojiPage::tr_text("Objects");
    if (key == "Symbols") return EmojiPage::tr_text("Symbols");
    return key;
}

// Line icons, one color like the funnel and the gear, so the strip does not read as more emoji.
QString category_icon(const QString &key) {
    static const QHash<QString, QString> files{
        {RECENT, "recent"},        {"Smileys & Emotion", "smileys"}, {"People & Body", "people"}, {"Animals & Nature", "animals"},
        {"Food & Drink", "food"},  {"Travel & Places", "travel"},    {"Activities", "activities"}, {"Objects", "objects"},
        {"Symbols", "symbols"},
    };
    return ResourceManager::get_icon_path("emoji_categories/" + files.value(key, "smileys") + ".svg");
}

bool is_printable(const QKeyEvent *event) {
    if (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) return false;
    const QString text = event->text();
    return !text.isEmpty() && !text.at(0).isSpace() && text.at(0).isPrint();
}

// The strip and the grid share the images; both size them to the current scale and the screen they are on.
void sync_image_size(EmojiImages *images, const QWidget *widget) {
    if (images) images->set_size(scaled(EMOJI_PX), scaled(IMAGE_SIDE), widget->devicePixelRatioF());
}

// The emoji's image centered in `rect` at `side` logical pixels, or a dot while it is being drawn; true when drawn.
bool draw_emoji(QPainter &painter, const EmojiImages *images, const QString &emoji, const QRect &rect, qreal side, const QColor &dot) {
    const QImage image = images ? images->image(emoji) : QImage();
    const QPointF center = QRectF(rect).center();
    if (image.isNull()) {
        const qreal radius = scaled(PLACEHOLDER_RADIUS);
        painter.setPen(Qt::NoPen);
        painter.setBrush(dot);
        painter.drawEllipse(center, radius, radius);
        return false;
    }
    painter.drawImage(QRectF(center.x() - side / 2, center.y() - side / 2, side, side), image);
    return true;
}
}

// ================================================================
// Category strip
// ================================================================

EmojiCategoryStrip::EmojiCategoryStrip(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::PointingHandCursor);
    apply_scale();
}

void EmojiCategoryStrip::set_categories(const QStringList &icons, const QStringList &tooltips) {
    icons_ = icons;
    tooltips_ = tooltips;
    update();
}

void EmojiCategoryStrip::set_active(int index) {
    if (active_ == index) return;
    active_ = index;
    update();
}

void EmojiCategoryStrip::set_dimmed(bool dimmed) {
    if (dimmed_ == dimmed) return;
    dimmed_ = dimmed;
    update();
}

void EmojiCategoryStrip::set_theme(const Theme &theme, const QColor &ground) {
    theme_ = theme;
    ground_ = ground;
    update();
}

void EmojiCategoryStrip::apply_scale() {
    setFixedHeight(scaled(STRIP_HEIGHT));
    updateGeometry();
    update();
}

QRect EmojiCategoryStrip::button_rect(int index) const {
    // Centered below the 1px line along the top.
    const int top = 1 + (height() - 1 - scaled(STRIP_BUTTON_H)) / 2;
    return {scaled(STRIP_MARGIN_X) + index * scaled(STRIP_BUTTON_W + STRIP_SPACING), top, scaled(STRIP_BUTTON_W), scaled(STRIP_BUTTON_H)};
}

QSize EmojiCategoryStrip::sizeHint() const {
    const int count = static_cast<int>(icons_.size());
    return {scaled(STRIP_MARGIN_X * 2) + count * scaled(STRIP_BUTTON_W + STRIP_SPACING), height()};
}

int EmojiCategoryStrip::index_at(const QPoint &pos) const {
    for (int i = 0; i < icons_.size(); ++i)
        if (button_rect(i).contains(pos)) return i;
    return -1;
}

void EmojiCategoryStrip::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    painter.fillRect(rect(), ground_);
    painter.fillRect(QRect(0, 0, width(), 1), ThemeStyleGenerator(theme_).divider());
    const auto &c = theme_.colors;
    const qreal radius = scaled(RADIUS);
    const int icon = scaled(STRIP_ICON_PX);
    for (int i = 0; i < icons_.size(); ++i) {
        const QRect rect = button_rect(i);
        // A search shows one list of results, so no category is current.
        const bool current = i == active_ && !dimmed_;
        if (i == hovered_) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(c.bg_hover));
            painter.drawRoundedRect(rect, radius, radius);
        }
        // The current one is marked the way the group bar marks the current group.
        if (current) {
            const qreal line = scaled_f(STRIP_UNDERLINE);
            const int inset = scaled(STRIP_UNDERLINE_INSET);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(c.accent_primary));
            painter.drawRoundedRect(QRectF(rect.left() + inset, rect.bottom() + 1, rect.width() - 2 * inset, line), line / 2, line / 2);
        }
        const QString &color = current ? c.text_accent : i == hovered_ ? c.text_primary : c.text_secondary;
        painter.setOpacity(dimmed_ ? 0.4 : 1.0);
        tinted_icon(icons_[i], color).paint(&painter, QRect(rect.center().x() - icon / 2 + 1, rect.center().y() - icon / 2 + 1, icon, icon));
        painter.setOpacity(1.0);
    }
}

void EmojiCategoryStrip::mouseMoveEvent(QMouseEvent *event) {
    const int index = index_at(event->position().toPoint());
    if (index == hovered_) return;
    hovered_ = index;
    update();
}

void EmojiCategoryStrip::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return;
    const int index = index_at(event->position().toPoint());
    if (index >= 0) emit category_clicked(index);
}

void EmojiCategoryStrip::leaveEvent(QEvent *event) {
    hovered_ = -1;
    update();
    QWidget::leaveEvent(event);
}

bool EmojiCategoryStrip::event(QEvent *event) {
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        const int index = index_at(help->pos());
        if (index >= 0 && index < tooltips_.size()) QToolTip::showText(help->globalPos(), tooltips_[index], this, button_rect(index));
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

// ================================================================
// Grid
// ================================================================

EmojiGrid::EmojiGrid(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
}

void EmojiGrid::set_sections(QList<EmojiSection> sections) {
    sections_ = std::move(sections);
    hovered_ = pressed_ = -1;
    cursor_.reset();
    relayout();
    updateGeometry();
    update();
}

void EmojiGrid::set_empty_text(const QString &text) {
    empty_text_ = text;
    update();
}

void EmojiGrid::set_tail_space(int height) { tail_space_ = height; }

void EmojiGrid::set_theme(const Theme &theme, const QColor &ground) {
    theme_ = theme;
    ground_ = ground;
    update();
}

void EmojiGrid::apply_scale() {
    relayout();
    updateGeometry();
    update();
}

int EmojiGrid::columns_for(int width) {
    return std::max(1, std::max(1, width - 2 * scaled(GRID_MARGIN_X)) / scaled(CELL_MIN_W));
}

int EmojiGrid::layout_for(int width, QVector<Cell> *cells, QVector<int> *section_tops, QVector<QVector<int>> *rows) const {
    const int margin = scaled(GRID_MARGIN_X), cell_h = scaled(CELL_H), header_h = scaled(HEADER_H);
    const int available = std::max(1, width - 2 * margin);
    const int columns = columns_for(width);
    int y = scaled(GRID_TOP);
    int row = 0;
    int last_top = 0;
    for (int s = 0; s < sections_.size(); ++s) {
        const auto &section = sections_[s];
        last_top = y;
        if (section_tops) section_tops->append(y);
        y += header_h;
        const int count = static_cast<int>(section.emojis.size());
        for (int i = 0; i < count; ++i) {
            const int column = i % columns;
            if (column == 0 && i > 0) {
                y += cell_h;
                ++row;
            }
            if (column == 0 && rows) rows->append(QVector<int>());
            if (cells) {
                // Cells share the width evenly, so the columns end flush with the right margin.
                const int left = margin + column * available / columns;
                const int right = margin + (column + 1) * available / columns;
                cells->append({section.emojis[i], QRect(left, y, right - left, cell_h), row, s, i});
                if (rows) rows->back().append(static_cast<int>(cells->size()) - 1);
            }
        }
        if (count > 0) {
            y += cell_h;
            ++row;
        }
    }
    y += scaled(GRID_BOTTOM);
    return sections_.isEmpty() ? y : std::max(y, last_top + tail_space_);
}

void EmojiGrid::relayout() {
    cells_.clear();
    section_tops_.clear();
    rows_.clear();
    layout_for(width(), &cells_, &section_tops_, &rows_);
    columns_ = columns_for(width());
    if (hovered_ >= count()) hovered_ = -1;
    if (cursor_ && *cursor_ >= count()) cursor_.reset();
}

int EmojiGrid::heightForWidth(int width) const { return layout_for(width, nullptr, nullptr, nullptr); }

QSize EmojiGrid::sizeHint() const { return {scaled(CELL_MIN_W) * 12 + scaled(GRID_MARGIN_X) * 2, heightForWidth(width())}; }

QString EmojiGrid::emoji_at(int index) const { return index >= 0 && index < count() ? cells_[index].emoji : QString(); }

QRect EmojiGrid::cell_rect(int index) const { return index >= 0 && index < count() ? cells_[index].rect : QRect(); }

int EmojiGrid::index_at(const QPoint &pos) const {
    for (int i = 0; i < count(); ++i)
        if (cells_[i].rect.contains(pos)) return i;
    return -1;
}

int EmojiGrid::section_top(int section) const { return section >= 0 && section < section_tops_.size() ? section_tops_[section] : 0; }

int EmojiGrid::section_at(int y) const {
    int found = section_tops_.isEmpty() ? -1 : 0;
    for (int i = 0; i < section_tops_.size(); ++i)
        if (section_tops_[i] <= y) found = i;
    return found;
}

std::pair<int, int> EmojiGrid::position_of(int index) const {
    if (index < 0 || index >= count()) return {-1, -1};
    return {cells_[index].section, cells_[index].offset};
}

int EmojiGrid::index_of(int section, int offset) const {
    for (int i = 0; i < count(); ++i)
        if (cells_[i].section == section && cells_[i].offset == offset) return i;
    return -1;
}

void EmojiGrid::set_cursor(std::optional<int> index) {
    if (index && (*index < 0 || *index >= count())) index.reset();
    if (cursor_ == index) return;
    const auto previous = cursor_;
    cursor_ = index;
    if (previous) update_cell(*previous);
    if (cursor_) {
        update_cell(*cursor_);
        emit cursor_moved(cells_[*cursor_].rect);
    }
}

void EmojiGrid::move_cursor(int dx, int dy) {
    if (cells_.isEmpty()) return;
    if (!cursor_) {
        set_cursor(0);
        return;
    }
    const int current = *cursor_;
    if (dx != 0) {
        set_cursor(std::clamp(current + dx, 0, count() - 1));
        return;
    }
    const int row = cells_[current].row;
    const int target_row = std::clamp(row + dy, 0, static_cast<int>(rows_.size()) - 1);
    if (target_row == row) return;
    // The nearest cell of the other row: sections end in short rows.
    const int x = cells_[current].rect.center().x();
    int best = rows_[target_row].front();
    for (const int index : rows_[target_row])
        if (std::abs(cells_[index].rect.center().x() - x) < std::abs(cells_[best].rect.center().x() - x)) best = index;
    set_cursor(best);
}

void EmojiGrid::update_cell(int index) {
    if (index >= 0 && index < count()) update(cells_[index].rect);
}

void EmojiGrid::paintEvent(QPaintEvent *event) {
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    const QRect area = event->rect();
    const auto &c = theme_.colors;
    painter.fillRect(area, ground_);

    if (sections_.isEmpty()) {
        if (empty_text_.isEmpty()) return;
        QFont font = this->font();
        font.setPixelSize(scaled(13));
        painter.setFont(font);
        painter.setPen(QColor(c.text_tertiary));
        painter.drawText(QRect(0, scaled(40), width(), scaled(24)), Qt::AlignCenter, empty_text_);
        return;
    }

    QFont header_font = font();
    header_font.setPixelSize(scaled(HEADER_PX));
    header_font.setBold(true);
    painter.setFont(header_font);
    painter.setPen(QColor(c.text_tertiary));
    const int margin = scaled(GRID_MARGIN_X), header_h = scaled(HEADER_H);
    for (int i = 0; i < sections_.size(); ++i) {
        const QRect header(margin + scaled(4), section_tops_[i], width() - 2 * margin - scaled(4), header_h);
        if (header.intersects(area)) painter.drawText(header.adjusted(0, 0, 0, -scaled(3)), Qt::AlignLeft | Qt::AlignBottom, sections_[i].title);
    }

    sync_image_size(images_, this);
    const qreal radius = scaled(RADIUS), side = scaled_f(IMAGE_SIDE);
    const QColor dot(c.bg_hover);
    QStringList missing;
    for (int i = 0; i < count(); ++i) {
        const Cell &cell = cells_[i];
        if (!cell.rect.intersects(area)) continue;
        QColor ground;
        if (i == pressed_ || (cursor_ && *cursor_ == i)) ground = QColor(c.bg_selected);
        else if (i == hovered_) ground = QColor(c.bg_hover);
        if (ground.isValid()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(ground);
            painter.drawRoundedRect(cell.rect, radius, radius);
        }
        if (!draw_emoji(painter, images_, cell.emoji, cell.rect, side, ground.isValid() ? QColor(c.bg_primary) : dot)) missing.append(cell.emoji);
    }
    if (!missing.isEmpty()) emit painted_without(missing);
}

void EmojiGrid::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    relayout();
}

void EmojiGrid::mouseMoveEvent(QMouseEvent *event) {
    const int index = index_at(event->position().toPoint());
    if (index == hovered_) return;
    const int previous = hovered_;
    hovered_ = index;
    update_cell(previous);
    update_cell(hovered_);
}

void EmojiGrid::mousePressEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return QWidget::mousePressEvent(event);
    pressed_ = index_at(event->position().toPoint());
    update_cell(pressed_);
}

void EmojiGrid::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return QWidget::mouseReleaseEvent(event);
    const int pressed = pressed_;
    pressed_ = -1;
    update_cell(pressed);
    if (pressed < 0 || pressed != index_at(event->position().toPoint())) return;
    // A copy: a receiver may rebuild the cells while the signal is still on the stack.
    const QString emoji = cells_[pressed].emoji;
    emit activated(emoji);
}

void EmojiGrid::leaveEvent(QEvent *event) {
    const int previous = hovered_;
    hovered_ = -1;
    update_cell(previous);
    QWidget::leaveEvent(event);
}

bool EmojiGrid::event(QEvent *event) {
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        const int index = index_at(help->pos());
        const QString name = index >= 0 && name_of_ ? name_of_(cells_[index].emoji) : QString();
        if (!name.isEmpty()) QToolTip::showText(help->globalPos(), name, this, cells_[index].rect);
        else QToolTip::hideText();
        return true;
    }
    return QWidget::event(event);
}

// ================================================================
// Page
// ================================================================

EmojiPage::EmojiPage(const Theme &theme, QWidget *parent) : QWidget(parent), theme_(theme) {
    auto [order, groups] = get_emoji_groups();
    groups_ = groups;
    category_keys_ = QStringList{QLatin1String(RECENT)} + order;

    images = new EmojiImages(this);
    strip = new EmojiCategoryStrip(this);
    grid = new EmojiGrid;
    grid->set_images(images);
    grid->set_name_source([this](const QString &emoji) { return name_of(emoji); });
    scroll = new QScrollArea(this);
    scroll->setObjectName("emojiScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    // The page sizes the grid itself: its height depends on its width.
    scroll->setWidgetResizable(false);
    scroll->setWidget(grid);
    scroll->viewport()->installEventFilter(this);
    grid->installEventFilter(this);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(scroll, 1);
    layout->addWidget(strip);

    connect(strip, &EmojiCategoryStrip::category_clicked, this, &EmojiPage::jump_to);
    connect(grid, &EmojiGrid::activated, this, &EmojiPage::emoji_activated);
    connect(grid, &EmojiGrid::cursor_moved, this, [this](const QRect &rect) { scroll->ensureVisible(rect.center().x(), rect.center().y(), 0, rect.height()); });
    connect(scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { sync_active_category(); });
    // The workers start only once a paint is done: loading the emoji font holds Qt's font database, and a paint
    // waiting for a font of its own would stall until then.
    connect(grid, &EmojiGrid::painted_without, this, [this](const QStringList &emojis) {
        QTimer::singleShot(0, this, [this, emojis] {
            images->request(emojis, true);
            if (draw_ahead_pending_) {
                draw_ahead_pending_ = false;
                draw_ahead();
            }
        });
    });
    connect(images, &EmojiImages::ready, grid, qOverload<>(&QWidget::update));

    set_theme(theme, 0);
    retranslate();
}

void EmojiPage::set_theme(const Theme &theme, int opacity) {
    theme_ = theme;
    opacity_ = opacity;
    const ThemeStyleGenerator generator(theme);
    strip->set_theme(theme, generator.emoji_page_ground(opacity));
    grid->set_theme(theme, generator.emoji_page_ground(opacity));
    scroll->setStyleSheet(generator.generate_emoji_page_style());
}

void EmojiPage::apply_scale() {
    strip->apply_scale();
    grid->apply_scale();
    set_theme(theme_, opacity_);
    fit_grid();
}

void EmojiPage::retranslate() {
    language_ = I18nManager::get_current_language();
    QStringList icons, tooltips;
    for (const QString &key : category_keys_) {
        icons.append(category_icon(key));
        tooltips.append(category_title(key));
    }
    strip->set_categories(icons, tooltips);
    grid->set_empty_text(tr_text("No emoji found"));
    rebuild();
}

QString EmojiPage::name_of(const QString &emoji) const { return emoji_name(emoji_names(language_), emoji); }

void EmojiPage::set_query(const QString &query) {
    const QString trimmed = query.trimmed();
    if (trimmed == query_) return;
    query_ = trimmed;
    rebuild();
    scroll->verticalScrollBar()->setValue(0);
    sync_active_category();
}

void EmojiPage::set_recents(const QStringList &recents) {
    recents_ = recents.mid(0, MAX_RECENT);
    rebuild();
}

void EmojiPage::add_recent(const QString &emoji) {
    if (emoji.isEmpty()) return;
    QStringList next{emoji};
    for (const QString &existing : recents_)
        if (existing != emoji && next.size() < MAX_RECENT) next.append(existing);
    if (next == recents_) return;
    const auto [cursor_section, cursor_offset] = grid->position_of(grid->cursor().value_or(-1));
    const QString cursor_key = cursor_section >= 0 ? grid->sections()[cursor_section].key : QString();
    // Recently Used sits above everything, so the view keeps its place by the section below it.
    QScrollBar *bar = scroll->verticalScrollBar();
    const int value = bar->value();
    const int below = query_.isEmpty() ? grid->section_top(recents_.isEmpty() ? 0 : 1) : 0;
    recents_ = next;
    rebuild();
    if (value > 0 && query_.isEmpty()) bar->setValue(value + grid->section_top(1) - below);
    if (cursor_key.isEmpty()) return;
    // A cursor in Recently Used follows the emoji to the front; elsewhere it keeps its place.
    for (int s = 0; s < grid->sections().size(); ++s)
        if (grid->sections()[s].key == cursor_key) grid->set_cursor(grid->index_of(s, cursor_key == QLatin1String(RECENT) ? 0 : cursor_offset));
}

void EmojiPage::rebuild() {
    QList<EmojiSection> sections;
    if (query_.isEmpty()) {
        if (!recents_.isEmpty()) sections.append({QLatin1String(RECENT), category_title(QLatin1String(RECENT)), recents_});
        for (int i = 1; i < category_keys_.size(); ++i) sections.append({category_keys_[i], category_title(category_keys_[i]), groups_.value(category_keys_[i])});
    } else {
        QStringList all;
        for (int i = 1; i < category_keys_.size(); ++i) all += groups_.value(category_keys_[i]);
        QList<const QHash<QString, QString> *> tables{&emoji_names(language_)};
        if (language_ != "en") tables.append(&emoji_names("en"));
        const QStringList found = filter_emoji(all, query_, tables);
        if (!found.isEmpty()) sections.append({QLatin1String(SEARCH), tr_text("Search Results"), found});
    }
    grid->set_sections(sections);
    strip->set_dimmed(!query_.isEmpty());
    fit_grid();
}

void EmojiPage::fit_grid() {
    const int width = scroll->viewport()->width();
    if (width <= 0) return;
    grid->set_tail_space(scroll->viewport()->height());
    grid->resize(width, std::max(scroll->viewport()->height(), grid->heightForWidth(width)));
}

void EmojiPage::sync_active_category() {
    if (!query_.isEmpty()) return;
    const auto &sections = grid->sections();
    if (sections.isEmpty()) return;
    QScrollBar *bar = scroll->verticalScrollBar();
    const int section = grid->section_at(bar->value() + scaled(HEADER_H));
    if (section >= 0) strip->set_active(static_cast<int>(category_keys_.indexOf(sections[section].key)));
}

void EmojiPage::jump_to(int category) {
    if (category < 0 || category >= category_keys_.size()) return;
    if (!query_.isEmpty()) {
        emit clear_search_requested();
        // The window clears its box, which comes back here; without a window it is cleared here.
        set_query(QString());
    }
    const QString key = category_keys_[category];
    const auto &sections = grid->sections();
    int top = 0;
    for (int i = 0; i < sections.size(); ++i)
        if (sections[i].key == key) top = grid->section_top(i);
    scroll->verticalScrollBar()->setValue(top);
    strip->set_active(category);
}

void EmojiPage::draw_ahead() {
    // Recently Used first, then every group in order; painting moves the rows in view to the front.
    sync_image_size(images, grid);
    images->request(recents_, true);
    QStringList all;
    for (int i = 1; i < category_keys_.size(); ++i) all += groups_.value(category_keys_[i]);
    images->request(all, false);
}

void EmojiPage::release_images() { images->clear(); }

void EmojiPage::warm_up() {
    sync_image_size(images, this);
    images->request(recents_, false);
}

void EmojiPage::set_strip_open(bool open) { strip->setVisible(open); }

void EmojiPage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    draw_ahead_pending_ = true;
}

void EmojiPage::set_search_input(QWidget *search_input) {
    if (search_input_) search_input_->removeEventFilter(this);
    search_input_ = search_input;
    if (search_input_) search_input_->installEventFilter(this);
}

bool EmojiPage::handle_key(int key, bool auto_repeat) {
    const bool entered = grid->cursor().has_value();
    switch (key) {
    case Qt::Key_Left:
    case Qt::Key_Right:
        if (!entered) return false;
        grid->move_cursor(key == Qt::Key_Left ? -1 : 1, 0);
        return true;
    case Qt::Key_Down:
        if (entered) grid->move_cursor(0, 1);
        else grid->set_cursor(0);
        return true;
    case Qt::Key_Up:
        if (!entered) return true;
        // A held key stops at the top row instead of running out of the grid.
        if (grid->cursor_row() == 0) {
            if (!auto_repeat) grid->set_cursor(std::nullopt);
            return true;
        }
        grid->move_cursor(0, -1);
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (entered || !query_.isEmpty()) activate_cursor();
        else grid->set_cursor(0);
        return true;
    default:
        return false;
    }
}

bool EmojiPage::leave_grid() {
    if (!grid->cursor()) return false;
    grid->set_cursor(std::nullopt);
    return true;
}

void EmojiPage::activate_cursor() {
    if (grid->count() == 0) return;
    emit emoji_activated(grid->emoji_at(grid->cursor().value_or(0)));
}

void EmojiPage::focus_grid() { grid->setFocus(Qt::OtherFocusReason); }

bool EmojiPage::eventFilter(QObject *obj, QEvent *event) {
    if (obj == scroll->viewport() && event->type() == QEvent::Resize) {
        fit_grid();
        return false;
    }
    if (event->type() != QEvent::KeyPress || !isVisible()) return QWidget::eventFilter(obj, event);
    auto *key_event = static_cast<QKeyEvent *>(event);
    const int key = key_event->key();
    if (obj == search_input_.data()) {
        // Left and right edit the search text; down carries on in the grid, and up does once in it.
        if (key == Qt::Key_Down || (key == Qt::Key_Up && grid->cursor())) {
            handle_key(key, key_event->isAutoRepeat());
            focus_grid();
            return true;
        }
        return false;
    }
    if (obj == grid) {
        if (handle_key(key, key_event->isAutoRepeat())) return true;
        if (key == Qt::Key_Left || key == Qt::Key_Right) {
            emit switch_group_requested(key == Qt::Key_Right ? 1 : -1);
            return true;
        }
        if (is_printable(key_event)) {
            emit text_typed(key_event->text());
            return true;
        }
    }
    return QWidget::eventFilter(obj, event);
}
}
