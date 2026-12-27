#include "stitch/scroll_window.h"
#include "capture/capture_service.h"
#include "core/clipboard_utils.h"
#include "core/i18n.h"
#include "core/input_hub.h"
#include "core/logger.h"
#include "core/platform_utils.h"
#include "core/qt_utils.h"
#include "core/shortcut_manager.h"
#include "core/save.h"
#include "core/file_names.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "pin/pin_manager.h"
#include "pin/pin_window.h"
#include "settings/tool_settings.h"
#include "stitch/auto_scroll.h"
#include "stitch/change_watch.h"
#include "stitch/scroll_toolbar.h"
#include "text_recognition/result_window.h"
#include "translation/translation_manager.h"
#include "ui/dialogs.h"
#include "ui/motion.h"
#include "ui/save_image_dialog.h"
#include "ui/toast.h"
#include <algorithm>
#include <QApplication>
#include <QCursor>
#include <QDateTime>
#include <QEventLoopLocker>
#include <QGuiApplication>
#include <QFileInfo>
#include <QLinearGradient>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QScreen>
#include <QStyleHints>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "capture/mac_screen.h"
#endif

namespace jietuba {
namespace {
const QString MODULE_TAG = "LongStitch";
QString tr_text(const char *text) { return i18n_tr(text, "ScrollCaptureWindow"); }

// INFO when forced (always kept), DEBUG otherwise (filtered by the global level).
void log_stitch(const LogMsg &message, bool force = false) {
    if (force) log_info(message, MODULE_TAG);
    else log_debug(message, MODULE_TAG);
}

const QString INPUT_WATCHER = "stitch";
// Two grabs this far apart that match mean the picture has settled.
constexpr int STILL_CHECK_MS = 40;
constexpr int STILL_CHECK_TRIES = 6;
// The can't-join hint appears this late: an isolated odd frame (a white flash, mid
// animation) is usually followed at once by a good one, and the hint should not flash.
constexpr int WARNING_DELAY_MS = 600;
// Left and right Shift.
const std::vector<quint32> SHIFT_KEYS = {0xA0, 0xA1};
#ifdef Q_OS_MACOS
constexpr bool PAGES_SPRING_BACK = true;
#else
constexpr bool PAGES_SPRING_BACK = false;
#endif
// No new frame for this long: the page is at rest. A trackpad's spring back moves all the way to its end.
constexpr int REST_MS = 400;
#ifdef Q_OS_MACOS
constexpr int SHIFT_POLL_MS = 30;
constexpr int POINTER_POLL_MS = 30;
#endif
// The preview panel's fixed side; thumbnails are generated for it.
constexpr int PREVIEW_SIDE = 190;
// Columns at the right left out of matching: a scroll bar's thumb moves on its own.
constexpr int IGNORE_RIGHT_PIXELS = 20;
const QColor BOX_COLOR(82, 196, 26);
constexpr int BASE_FADE = 28;
constexpr int BASE_MARGIN = 24;
// A panel the pointer rests on keeps a quarter of its strength: what lies beneath stays
// readable and the panel is still seen to be there. The delay leaves a pointer that only
// passes over it alone.
constexpr double HOVER_OPACITY = 0.25;
constexpr int HOVER_DELAY_MS = 200;
constexpr int HOVER_POLL_MS = 50;

// No change along the stitch direction (a white screen, mid repaint): nothing to stitch,
// and two matching grabs of it do not count as settled. Vertically every row is the
// same; horizontally columns are stitched, so every row is one colour.
bool blank(const GrabbedFrame &frame, bool horizontal) {
    const qsizetype stride = static_cast<qsizetype>(frame.width) * 4;
    const char *data = frame.bgra.constData();
    if (horizontal) {
        for (int row = 0; row < frame.height; ++row) {
            const char *line = data + row * stride;
            for (int x = 1; x < frame.width; ++x)
                if (std::memcmp(line + x * 4, line, 4) != 0) return false;
        }
        return true;
    }
    for (int row = 1; row < frame.height; ++row)
        if (std::memcmp(data + row * stride, data, static_cast<size_t>(stride)) != 0) return false;
    return true;
}

void make_click_through(QWidget *widget) {
#ifdef Q_OS_WIN
    const auto hwnd = reinterpret_cast<HWND>(widget->winId());
    const LONG ex_style = GetWindowLongW(hwnd, GWL_EXSTYLE);
    SetWindowLongW(hwnd, GWL_EXSTYLE, ex_style | WS_EX_TRANSPARENT | WS_EX_LAYERED);
#else
    set_window_click_through(static_cast<quintptr>(widget->winId()), true);
#endif
}

// The most pixels to a coordinate among the screens rect touches, which is what a capture of it has.
qreal capture_ratio(const QRect &rect) {
    qreal ratio = 1.0;
    for (const auto *screen : QGuiApplication::screens())
        if (screen->geometry().intersects(rect)) ratio = std::max(ratio, screen->devicePixelRatio());
    return ratio;
}

QString screen_repr(const QScreen *screen) { return screen ? screen->name() : QString("None"); }
}

PreviewPanel::PreviewPanel(QWidget *parent) : QWidget(parent), hover_timer_(this) {
    setWindowFlags(Qt::WindowStaysOnTopHint | Qt::FramelessWindowHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    set_shows_in_place(*this);
    fixed_side_ = scaled(PREVIEW_SIDE);
    // A square placeholder at first.
    panel_rect_ = QRect(0, 0, fixed_side_, fixed_side_);
    resize(fixed_side_, fixed_side_);
    build_ui();
    setup_mouse_transparent();
    fade_ = new QPropertyAnimation(this, "windowOpacity", this);
    fade_->setEasingCurve(QEasingCurve::InOutQuad);
    hover_timer_.setInterval(HOVER_POLL_MS);
    connect(&hover_timer_, &QTimer::timeout, this, &PreviewPanel::update_hover_fade);
    hover_timer_.start();
}

void PreviewPanel::update_hover_fade() {
    const bool over = isVisible() && panel_geometry().contains(QCursor::pos());
    if (!over) hover_since_.invalidate();
    else if (!hover_since_.isValid()) hover_since_.start();
    const bool fade = over && hover_since_.elapsed() >= HOVER_DELAY_MS;
    if (fade == faded_) return;
    faded_ = fade;
    fade_->stop();
    fade_->setDuration(std::max(1, motion::duration(motion::SLOW_MS)));
    fade_->setStartValue(windowOpacity());
    fade_->setEndValue(fade ? HOVER_OPACITY : 1.0);
    fade_->start();
}

void PreviewPanel::setup_mouse_transparent() {
    make_click_through(this);
    log_stitch(T("[OK] PreviewPanel 已设置为鼠标穿透模式"));
    capture_excluded_ = false;
}

void PreviewPanel::build_ui() {
    // Stitch failures are written at the top: the panel is click-through, so tooltips never show.
    warning_label = new QLabel(this);
    warning_label->setAlignment(Qt::AlignCenter);
    warning_label->setWordWrap(true);
    set_own_style(warning_label, QString("background: rgba(255, 77, 79, 0.92);color: white;border-radius: %1px;padding: %2px %3px;font-size: %4pt;font-weight: 600;")
                                     .arg(scaled(6))
                                     .arg(scaled(4))
                                     .arg(scaled(8))
                                     .arg(scaled(9)));
    warning_label->hide();
    place_warning();
}

void PreviewPanel::place_warning() {
    const int margin = scaled(8);
    warning_label->setFixedWidth(std::max(scaled(60), panel_rect_.width() - 2 * margin));
    warning_label->adjustSize();
    warning_label->move(panel_rect_.topLeft() + QPoint(margin, margin));
}

void PreviewPanel::set_capture_excluded(bool exclude) {
    if (exclude == capture_excluded_) return;
    if (set_window_exclude_from_capture(static_cast<quintptr>(winId()), exclude)) capture_excluded_ = exclude;
}

void PreviewPanel::closeEvent(QCloseEvent *event) {
    // Restores capture on close.
    if (capture_excluded_) set_capture_excluded(false);
    QWidget::closeEvent(event);
}

void PreviewPanel::update_preview(const QImage &image, const QString &scroll_direction, const std::optional<std::pair<int, int>> &box) {
    vertical_ = scroll_direction != "horizontal";
    if (image.isNull()) {
        image_ = QImage();
        box_.reset();
        offset_ = 0;
        update(panel_rect_);
        return;
    }
    image_ = image;
    const qreal ratio = image.devicePixelRatio();
    if (box) box_ = {qRound(box->first / ratio), qRound(box->second / ratio)};
    const int side = fixed_side_;
    const QSize size = size_on_screen(image);
    const int total = vertical_ ? size.height() : size.width();
    const int length = std::min(std::max(total, side), max_length());
    const QRect old = panel_rect_;
    panel_rect_.setSize(vertical_ ? QSize(side, length) : QSize(length, side));
    offset_ = follow(total, length);
    place_warning();
    update(old.united(panel_rect_));
}

void PreviewPanel::place(const QPoint &top_left, const QRect &screen) {
    const QRect strip = vertical_ ? QRect(top_left.x(), screen.top(), fixed_side_, screen.height()) : QRect(screen.left(), top_left.y(), screen.width(), fixed_side_);
    if (geometry() != strip) setGeometry(strip);
    const QRect old = panel_rect_;
    panel_rect_.moveTopLeft(top_left - strip.topLeft());
    place_warning();
    update(old.united(panel_rect_));
}

int PreviewPanel::max_length() const {
    QScreen *screen = QApplication::primaryScreen();
    if (parentWidget() && parentWidget()->screen()) screen = parentWidget()->screen();
    if (!screen) return 800;
    const auto geometry = screen->geometry();
    return (vertical_ ? geometry.height() : geometry.width()) - 60;
}

int PreviewPanel::follow(int total, int length) const {
    if (total <= length) return 0;
    int offset = std::min(offset_, total - length);
    if (box_) {
        const auto [start, end] = *box_;
        const int margin = std::min(scaled(BASE_MARGIN), std::max(0, python_floordiv(length - (end - start), 2)));
        if (start < offset + margin) offset = start - margin;
        else if (end > offset + length - margin) offset = end + margin - length;
    }
    return std::max(0, std::min(offset, total - length));
}

void PreviewPanel::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.translate(panel_rect_.topLeft());
    const int radius = scaled(8);
    QPainterPath outline;
    outline.addRoundedRect(QRectF(QPointF(), QSizeF(panel_rect_.size())).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    painter.fillPath(outline, QColor(0, 0, 0, 64));
    if (!image_.isNull()) {
        painter.setClipPath(outline);
        paint_content(painter);
        painter.setClipping(false);
    }
    painter.setPen(QPen(QColor(0, 0, 0, 204), 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(outline);
    painter.end();
}

void PreviewPanel::paint_content(QPainter &painter) {
    const QSize size = size_on_screen(image_);
    const qreal ratio = image_.devicePixelRatio();
    const bool vertical = vertical_;
    const int offset = offset_;
    const int total = vertical ? size.height() : size.width();
    const int w = panel_rect_.width(), h = panel_rect_.height();
    const int length = vertical ? h : w;
    const int visible = std::min(total, length);
    // Centred when the thumbnail is shorter than the panel.
    const int lead = python_floordiv(length - visible, 2);
    const QRectF target = vertical ? QRectF(0, lead, size.width(), visible) : QRectF(lead, 0, visible, size.height());
    const QPointF from = vertical ? QPointF(0, offset) : QPointF(offset, 0);
    painter.drawImage(target, image_, QRectF(from * ratio, target.size() * ratio));

    if (box_) {
        const int pen_width = scaled(2);
        const double inset = pen_width / 2.0;
        const int start = box_->first - offset + lead, end = box_->second - offset + lead;
        painter.setPen(QPen(BOX_COLOR, pen_width));
        painter.setBrush(Qt::NoBrush);
        if (vertical) painter.drawRect(QRectF(inset, start + inset, w - pen_width, end - start - pen_width));
        else painter.drawRect(QRectF(start + inset, inset, end - start - pen_width, h - pen_width));
    }
    if (offset > 0) paint_clipped_edge(painter, true);
    if (offset + length < total) paint_clipped_edge(painter, false);
}

void PreviewPanel::paint_clipped_edge(QPainter &painter, bool at_start) {
    const int w = panel_rect_.width(), h = panel_rect_.height(), fade = scaled(BASE_FADE);
    const double arm = scaled(6), gap = scaled(10);
    QLinearGradient gradient;
    QRectF area;
    QPolygonF points;
    if (vertical_) {
        const int edge = at_start ? 0 : h, inner = at_start ? fade : h - fade;
        gradient = QLinearGradient(0, edge, 0, inner);
        area = QRectF(0, std::min(edge, inner), w, fade);
        const double cx = w / 2.0, cy = at_start ? gap : h - gap;
        const double tip = at_start ? -arm / 2 : arm / 2;
        points << QPointF(cx - arm, cy - tip) << QPointF(cx, cy + tip) << QPointF(cx + arm, cy - tip);
    } else {
        const int edge = at_start ? 0 : w, inner = at_start ? fade : w - fade;
        gradient = QLinearGradient(edge, 0, inner, 0);
        area = QRectF(std::min(edge, inner), 0, fade, h);
        const double cx = at_start ? gap : w - gap, cy = h / 2.0;
        const double tip = at_start ? -arm / 2 : arm / 2;
        points << QPointF(cx - tip, cy - arm) << QPointF(cx + tip, cy) << QPointF(cx - tip, cy + arm);
    }
    gradient.setColorAt(0, QColor(0, 0, 0, 150));
    gradient.setColorAt(1, QColor(0, 0, 0, 0));
    painter.fillRect(area, gradient);
    QPen pen(QColor(255, 255, 255, 230), scaled(2));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.drawPolyline(points);
}

void PreviewPanel::show_warning(const QString &message) {
    warning_label->setText(message);
    place_warning();
    warning_label->raise();
    warning_label->show();
}

void PreviewPanel::clear_warning() { warning_label->hide(); }

ScrollCaptureWindow::ScrollCaptureWindow(const QRect &capture_rect, QWidget *parent, ToolSettingsManager *config_manager)
    : QWidget(parent), capture_rect(capture_rect), config_manager(config_manager), warning_timer_(this), still_timer_(this) {
    static quint64 next_mouse_window = 0; // GUI thread only; old queued clicks must not target a new window.
    mouse_watcher_ = QString("stitch-mouse-%1").arg(++next_mouse_window);
    if (auto *target = QApplication::widgetAt(capture_rect.center())) mouse_target_ = target->window();
    core_rect_ = capture_rect;
    pixel_ratio_ = capture_ratio(capture_rect);
    warning_timer_.setSingleShot(true);
    connect(&warning_timer_, &QTimer::timeout, this, &ScrollCaptureWindow::show_pending_warning);
    // Read for each capture: a change in the settings applies to the next one.
    auto *settings = config_manager ? config_manager : get_tool_settings_manager();
    stitcher_ = new IncrementalStitcher(qRound(scaled(PREVIEW_SIDE) * pixel_ratio_), qRound(IGNORE_RIGHT_PIXELS * pixel_ratio_),
                                        qRound(settings->get_long_stitch_ignore_top_pixels() * pixel_ratio_), this);
    connect(stitcher_, &IncrementalStitcher::frame_done, this, &ScrollCaptureWindow::on_frame_stitched, Qt::QueuedConnection);
    connect(stitcher_, &IncrementalStitcher::crop_done, this, &ScrollCaptureWindow::on_cropped, Qt::QueuedConnection);
    connect(stitcher_, &IncrementalStitcher::extension_ready, this, &ScrollCaptureWindow::on_extension_ready, Qt::QueuedConnection);
    auto_scroller_ = new AutoScroller([this](AutoScroller::Done done) { capture_when_still(std::move(done)); }, inject_wheel, {}, this);
    connect(auto_scroller_, &AutoScroller::stopped, this, &ScrollCaptureWindow::on_auto_scroll_stopped);
    change_watch_ = new ChangeWatch(capture_rect, {}, this);
    connect(change_watch_, &ChangeWatch::changed, this, &ScrollCaptureWindow::on_screen_changed, Qt::QueuedConnection);

    use_hdr_ = uses_hdr_engine();

    still_timer_.setSingleShot(true);
    connect(&still_timer_, &QTimer::timeout, this, &ScrollCaptureWindow::check_still);
    rest_timer_.setSingleShot(true);
    connect(&rest_timer_, &QTimer::timeout, this, [this] { if (stitcher_) stitcher_->settle(); });

    setup_window();
    setup_ui();
    setup_input();
    setup_floating_toolbar();
    setup_preview_panel();

    // Checks and fixes the window position once more after 200 ms.
    position_fix_timer_.setSingleShot(true);
    connect(&position_fix_timer_, &QTimer::timeout, this, &ScrollCaptureWindow::force_fix_window_position);
    position_fix_timer_.start(200);
}

ScrollCaptureWindow *active_scroll_capture() {
    return qobject_cast<ScrollCaptureWindow *>(qApp->property("_scroll_window").value<QObject *>());
}

ScrollCaptureWindow *start_scroll_capture(const QRect &rect, ToolSettingsManager *config) {
    QRect desktop;
    for (auto *screen : QApplication::screens()) desktop = desktop.united(screen->geometry());
    const auto region = rect.intersected(desktop);
    if (region.width() < 2 || region.height() < 2) return nullptr;
    // A new selection replaces the running capture. Close it before the new window
    // registers its input watchers, which share names with the old one's.
    if (auto *existing = active_scroll_capture()) existing->close();
    auto *window = new ScrollCaptureWindow(region, nullptr, config);
    qApp->setProperty("_scroll_window", QVariant::fromValue<QObject *>(window));
    QObject::connect(window, &QObject::destroyed, qApp, [window] {
        if (qApp->property("_scroll_window").value<QObject *>() == window) qApp->setProperty("_scroll_window", QVariant());
        request_trim_working_set(1000);
    });
    window->show();
    raise_in_place(*window);
#ifndef Q_OS_MACOS
    window->activateWindow();
#endif
    return window;
}

QPoint ScrollCaptureWindow::correct_window_position(int border_width) const { return QPoint(capture_rect.x() - border_width, capture_rect.y() - border_width); }

void ScrollCaptureWindow::setup_window() {
    setWindowFlags(Qt::WindowStaysOnTopHint | Qt::FramelessWindowHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_DeleteOnClose);
    set_shows_in_place(*this);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    // Room for the border; the capture region itself excludes it. The toolbar is separate.
    const int border_width = 3;
    const auto position = correct_window_position(border_width);
    setGeometry(position.x(), position.y(), capture_rect.width() + border_width * 2, capture_rect.height() + border_width * 2);
}

void ScrollCaptureWindow::setup_ui() {
    // Only the transparent bordered area remains.
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(3, 3, 3, 3);
    layout->setSpacing(0);
    transparent_area = new QWidget;
    transparent_area->setFixedSize(capture_rect.width(), capture_rect.height());
    layout->addWidget(transparent_area);
}

void ScrollCaptureWindow::setup_floating_toolbar() {
    toolbar = new FloatingToolbar(this);
    toolbar->reposition = [this] { position_floating_toolbar(); };
    connect(toolbar, &FloatingToolbar::direction_changed, this, &ScrollCaptureWindow::toggle_direction);
    connect(toolbar, &FloatingToolbar::auto_scroll_clicked, this, &ScrollCaptureWindow::toggle_auto_scroll);
    connect(toolbar, &FloatingToolbar::crop_requested, this, &ScrollCaptureWindow::crop);
    connect(toolbar, &FloatingToolbar::save_clicked, this, &ScrollCaptureWindow::on_save);
    connect(toolbar, &FloatingToolbar::ocr_clicked, this, &ScrollCaptureWindow::on_text_recognize);
    connect(toolbar, &FloatingToolbar::translate_clicked, this, &ScrollCaptureWindow::on_translate);
    connect(toolbar, &FloatingToolbar::pin_clicked, this, &ScrollCaptureWindow::on_pin);
    connect(toolbar, &FloatingToolbar::finish_clicked, this, &ScrollCaptureWindow::on_finish);
    connect(toolbar, &FloatingToolbar::cancel_clicked, this, &ScrollCaptureWindow::on_cancel);
    toolbar->set_result_size(qRound(capture_rect.width() * pixel_ratio_), qRound(capture_rect.height() * pixel_ratio_));
    position_floating_toolbar();
    toolbar->show();
}

void ScrollCaptureWindow::position_floating_toolbar() {
    if (!toolbar) return;
    const int margin = scaled(10);
    QScreen *screen_obj = screen();
    if (!screen_obj) screen_obj = QApplication::primaryScreen();
    const auto screen_geometry = screen_obj->geometry();
    const int tw = toolbar->width(), th = toolbar->height();

    // Horizontally centred x for the above/below options.
    int x_center = x() + python_floordiv(width() - tw, 2);
    x_center = std::max(screen_geometry.left() + margin, std::min(x_center, screen_geometry.right() - margin - tw));

    // 1: above the region.
    const int y_above = y() - th - margin;
    if (y_above >= screen_geometry.top() + margin) {
        toolbar->move(x_center, y_above);
        return;
    }
    // 2: below the region.
    const int y_below = y() + height() + margin;
    if (y_below + th <= screen_geometry.bottom() - margin) {
        toolbar->move(x_center, y_below);
        return;
    }
    // 3/4: left or right, when the region fills the height.
    int y_mid = y() + python_floordiv(height() - th, 2);
    y_mid = std::max(screen_geometry.top() + margin, std::min(y_mid, screen_geometry.bottom() - margin - th));
    if (x() - tw - margin >= screen_geometry.left() + margin) {
        toolbar->move(x() - tw - margin, y_mid);
    } else {
        int x_right = std::min(x() + width() + margin, screen_geometry.right() - margin - tw);
        x_right = std::max(screen_geometry.left() + margin, x_right);
        toolbar->move(x_right, y_mid);
    }
}

void ScrollCaptureWindow::setup_preview_panel() {
    preview_panel = new PreviewPanel(this);
    position_preview_panel();
    preview_panel->show();
    refresh_preview_panel();
}

void ScrollCaptureWindow::position_preview_panel() {
    if (!preview_panel) return;
    auto *panel = preview_panel.data();
    const int margin = 14;
    QScreen *screen_obj = screen();
    if (!screen_obj) screen_obj = QApplication::primaryScreen();
    const auto screen_geometry = screen_obj->geometry();
    const int screen_left = screen_geometry.x(), screen_top = screen_geometry.y();
    const int screen_right = screen_geometry.x() + screen_geometry.width(), screen_bottom = screen_geometry.y() + screen_geometry.height();
    const int capture_left = x(), capture_right = x() + width();
    const int capture_top = y(), capture_bottom = y() + height();

    // The toolbar's position, to stay clear of it.
    std::optional<QRect> toolbar_rect;
    if (toolbar) toolbar_rect = QRect(toolbar->x(), toolbar->y(), toolbar->width(), toolbar->height());
    const QSize size = panel->panel_size();
    const auto overlaps_toolbar = [&](int px, int py) { return toolbar_rect && toolbar_rect->intersects(QRect(px, py, size.width(), size.height())); };
    const auto put = [&](int px, int py) { panel->place(QPoint(px, py), screen_geometry); };

    if (preview_direction_ == "vertical") {
        // Vertical capture: left or right first, bottom edges aligned. A side is checked
        // against the longest the panel can grow, and a column the toolbar crosses moves out
        // past the toolbar, so the panel does not jump away once it grows into the toolbar.
        const auto bottom_aligned = [&](int length) { return std::max(screen_top + margin, std::min(capture_bottom - length, screen_bottom - length - margin)); };
        const int longest = std::max(size.height(), panel->max_length());
        const auto column_hits_toolbar = [&](int px) {
            return toolbar_rect && toolbar_rect->intersects(QRect(px, bottom_aligned(longest), size.width(), longest));
        };
        // 1: right.
        int x_right = capture_right + margin;
        if (column_hits_toolbar(x_right)) x_right = toolbar_rect->x() + toolbar_rect->width() + margin;
        if (x_right + size.width() <= screen_right - margin) {
            put(x_right, bottom_aligned(size.height()));
            return;
        }
        // 2: left.
        int x_left = capture_left - size.width() - margin;
        if (column_hits_toolbar(x_left)) x_left = toolbar_rect->x() - size.width() - margin;
        if (x_left >= screen_left + margin) {
            put(x_left, bottom_aligned(size.height()));
            return;
        }
        // 3: above, centred.
        int y_top = capture_top - size.height() - margin;
        if (toolbar_rect && toolbar_rect->bottom() >= y_top - margin) y_top = toolbar_rect->y() - size.height() - margin;
        if (y_top >= screen_top + margin) {
            int px = capture_left + python_floordiv(width() - size.width(), 2);
            px = std::max(screen_left + margin, std::min(px, screen_right - size.width() - margin));
            if (!overlaps_toolbar(px, y_top)) {
                put(px, y_top);
                return;
            }
        }
        // 4: below, centred.
        int y_bottom = capture_bottom + margin;
        if (toolbar_rect && toolbar_rect->top() <= y_bottom + size.height() + margin) y_bottom = toolbar_rect->bottom() + margin;
        if (y_bottom + size.height() <= screen_bottom - margin) {
            int px = capture_left + python_floordiv(width() - size.width(), 2);
            px = std::max(screen_left + margin, std::min(px, screen_right - size.width() - margin));
            if (!overlaps_toolbar(px, y_bottom)) {
                put(px, y_bottom);
                return;
            }
        }
    } else {
        // Horizontal capture: above, then below, right edges aligned. Above comes first since
        // the page's horizontal scrollbar usually runs along the region's bottom.
        // 1: above, over the toolbar when it is above too. Decided by the toolbar's side, not
        // by overlap, so the panel does not jump down once it grows into the toolbar.
        int y_top = capture_top - size.height() - margin;
        if (toolbar_rect && toolbar_rect->bottom() < capture_top) y_top = std::min(y_top, toolbar_rect->y() - size.height() - margin);
        if (y_top >= screen_top + margin) {
            int px = capture_right - size.width();
            px = std::max(screen_left + margin, std::min(px, screen_right - size.width() - margin));
            if (!overlaps_toolbar(px, y_top)) {
                put(px, y_top);
                return;
            }
        }
        // 2: below (further down when the toolbar is below too).
        int y_bottom = capture_bottom + margin;
        if (toolbar_rect) {
            const int tb_bottom = toolbar_rect->y() + toolbar_rect->height();
            // The toolbar is below the region: the panel goes under it.
            if (toolbar_rect->y() >= capture_bottom) y_bottom = std::max(y_bottom, tb_bottom + margin);
        }
        if (y_bottom + size.height() <= screen_bottom - margin) {
            int px = capture_right - size.width();
            px = std::max(screen_left + margin, std::min(px, screen_right - size.width() - margin));
            put(px, y_bottom);
            return;
        }
        // 3: right.
        const int x_right = capture_right + margin;
        if (x_right + size.width() <= screen_right - margin) {
            int py = capture_top + python_floordiv(height() - size.height(), 2);
            py = std::max(screen_top + margin, std::min(py, screen_bottom - size.height() - margin));
            if (!overlaps_toolbar(x_right, py)) {
                put(x_right, py);
                return;
            }
        }
        // 4: left.
        const int x_left = capture_left - size.width() - margin;
        if (x_left >= screen_left + margin) {
            int py = capture_top + python_floordiv(height() - size.height(), 2);
            py = std::max(screen_top + margin, std::min(py, screen_bottom - size.height() - margin));
            if (!overlaps_toolbar(x_left, py)) {
                put(x_left, py);
                return;
            }
        }
    }
    // Fallback: the screen's top-right corner, clear of the region and the toolbar.
    int px = screen_right - size.width() - margin;
    int py = screen_top + margin;
    if (overlaps_toolbar(px, py) && toolbar_rect) {
        py = toolbar_rect->bottom() + margin;
        if (py + size.height() > screen_bottom - margin) {
            px = screen_left + margin;
            py = screen_top + margin;
        }
    }
    put(px, py);
}

void ScrollCaptureWindow::refresh_preview_panel() {
    if (!preview_panel) return;
    preview_panel->update_preview(latest_preview_, preview_direction_, latest_box_);
    // The panel may have resized; place it clear of the region again.
    position_preview_panel();
}

void ScrollCaptureWindow::show_preview_warning(QString message) {
    warning_timer_.stop();
    pending_warning_.reset();
    preview_warning_active = true;
    if (preview_panel) preview_panel->show_warning(message);
}

void ScrollCaptureWindow::show_pending_warning() {
    if (pending_warning_) show_preview_warning(*pending_warning_);
}

void ScrollCaptureWindow::clear_preview_warning() {
    save_failure_through_ = -1;
    warning_timer_.stop();
    pending_warning_.reset();
    if (!preview_warning_active) return;
    preview_warning_active = false;
    if (preview_panel) preview_panel->clear_warning();
}

void ScrollCaptureWindow::handle_stitch_failure(const QString &hint, bool immediate) {
    stitch_failing_ = true;
    if (screenshots > 0) screenshots -= 1;
    if (immediate || preview_warning_active) {
        show_preview_warning(hint);
    } else {
        pending_warning_ = hint;
        if (!warning_timer_.isActive()) warning_timer_.start(WARNING_DELAY_MS);
    }
}

void ScrollCaptureWindow::setup_input() {
#ifdef Q_OS_MACOS
    // The mouse passes through whole windows only, so the border takes it just while the pointer is where it can be dragged.
    connect(&pointer_timer_, &QTimer::timeout, this, [this] {
        const QPoint position = mapFromGlobal(QCursor::pos());
        const bool draggable = drag_edge_ || (rect().contains(position) && edge_at(position));
        set_window_click_through(static_cast<quintptr>(winId()), !draggable);
    });
    pointer_timer_.start(POINTER_POLL_MS);
    // Nothing reports keys typed into other programs, but whether Shift is down can be asked.
    connect(&shift_timer_, &QTimer::timeout, this,
            [this] { on_key(INPUT_WATCHER, int(SHIFT_KEYS.front()), QGuiApplication::queryKeyboardModifiers().testFlag(Qt::ShiftModifier)); });
#else
    // Set on the GUI thread through the Windows API.
    make_click_through(transparent_area);
#endif
    log_stitch(T("[OK] 窗口已设置为鼠标穿透模式"));
    try {
        auto *hub = input_hub();
        key_connection_ = connect(hub, &InputHub::key, this, &ScrollCaptureWindow::on_key, Qt::QueuedConnection);
        mouse_connection_ = connect(hub, &InputHub::mouse_captured, this, &ScrollCaptureWindow::on_mouse_captured, Qt::QueuedConnection);
        input_hub_ = hub;
        qApp->installEventFilter(this);
    } catch (const std::exception &e) {
        log_stitch(T("[ERROR] 接入全局按键失败: {e}", {{"e", QString::fromUtf8(e.what())}}), true);
    }
}

bool ScrollCaptureWindow::eventFilter(QObject *object, QEvent *event) {
    // Refresh only on top-level layout/lifetime changes; no polling or pointer-move notifications.
    const auto type = event->type();
    if (input_hub_ && !mouse_sync_queued_ && (type == QEvent::Show || type == QEvent::Hide || type == QEvent::Move ||
        type == QEvent::Resize || type == QEvent::WindowActivate || type == QEvent::WindowDeactivate)) {
        if (auto *widget = qobject_cast<QWidget *>(object); widget && widget->isWindow()) {
            mouse_sync_queued_ = true;
            QTimer::singleShot(0, this, [this] { mouse_sync_queued_ = false; sync_mouse_capture(); });
        }
    }
    return QWidget::eventFilter(object, event);
}

void ScrollCaptureWindow::sync_mouse_capture() {
    if (!input_hub_) return;
    std::optional<InputHubMouseCapture> capture;
    if (stitcher_ && isVisible() && !drag_edge_ && !extension_pending_ && !quick_saving_ && !blocking_modal(this)) {
        const auto rect = [](const QRect &r) { return InputHubRect{r.left(), r.top(), r.x() + r.width(), r.y() + r.height()}; };
        capture = InputHubMouseCapture{rect(capture_rect), {}, {}};
        for (const auto &action : LONG_SCREENSHOT_MOUSE_ACTIONS()) {
            auto parts = get_long_screenshot_mouse_binding(config_manager, action.key).toLower().split('+');
            const auto gesture = parts.takeLast();
            if (gesture != "middle" && gesture != "right" && gesture != "doubleleft") continue;
            if (std::any_of(parts.begin(), parts.end(), [](const QString &key) { return key != "ctrl" && key != "alt" && key != "shift"; })) continue;
            capture->bindings.emplace_back(parts, gesture == "doubleleft" ? QString("left") : gesture);
        }
        // Our floating controls remain clickable. One of our own windows under the region
        // is the content being captured, not a control overlay.
        for (auto *widget : QApplication::topLevelWidgets()) {
            if (widget == this || widget == mouse_target_ || !widget->isVisible()) continue;
            // A normal settings window behind the browser must not punch a hole in
            // the capture region. Only floating controls or an active app window cover it.
            if (widget != toolbar && widget != preview_panel && !widget->isActiveWindow() && !(widget->windowFlags() & Qt::WindowStaysOnTopHint)) continue;
            capture->excluded.push_back(rect(widget == preview_panel ? preview_panel->panel_geometry() : widget->geometry()));
        }
        if (capture->bindings.empty()) capture.reset();
    }
    if (!capture) { mouse_presses_.clear(); last_double_click_.reset(); }
    input_hub_->native->capture_mouse(mouse_watcher_, capture);
}

void ScrollCaptureWindow::on_mouse_captured(const QString &watcher, const QStringList &modifiers, const QString &button,
                                           bool pressed, int x, int y, quint64 timestamp) {
    if (watcher != mouse_watcher_ || !stitcher_ || !isVisible() || drag_edge_ || extension_pending_ || quick_saving_ || blocking_modal(this)) return;
    const QPoint point(x, y);
    if (pressed) { mouse_presses_[button] = {point, binding_modifiers(modifiers.join('+')), timestamp}; return; }
    const auto found = mouse_presses_.find(button);
    if (found == mouse_presses_.end()) return;
    const auto press = found.value();
    mouse_presses_.erase(found);
    if (!capture_rect.contains(point) || (point - press.point).manhattanLength() > QApplication::startDragDistance()) {
        last_double_click_.reset();
        return;
    }
    QString gesture = button;
    if (button == "left") {
        const auto *hints = QGuiApplication::styleHints();
        const bool twice = last_double_click_ && last_double_click_->modifiers == press.modifiers &&
            quint32(press.time - last_double_click_->time) <= quint32(hints->mouseDoubleClickInterval()) &&
            (press.point - last_double_click_->point).manhattanLength() <= hints->mouseDoubleClickDistance();
        last_double_click_ = twice ? std::nullopt : std::optional<MouseClick>(press);
        if (!twice) return;
        gesture = "doubleleft";
    } else last_double_click_.reset();
    const auto qt_button = button == "left" ? Qt::LeftButton : button == "middle" ? Qt::MiddleButton : Qt::RightButton;
    QMouseEvent event(QEvent::MouseButtonRelease, QPointF(), QPointF(point), qt_button, Qt::NoButton, press.modifiers);
    for (const auto &action : LONG_SCREENSHOT_MOUSE_ACTIONS()) {
        if (mouse_gesture_binding_matches(get_long_screenshot_mouse_binding(config_manager, action.key), &event, gesture)) {
            trigger_mouse_action(action.key);
            break;
        }
    }
}

void ScrollCaptureWindow::trigger_mouse_action(const QString &action) {
    if (action == "copy") on_finish();
    else if (action == "pin") on_pin();
    else if (action == "save") on_save();
    else if (action == "quick_save") on_quick_save();
    else if (action == "close") on_cancel();
}

void ScrollCaptureWindow::on_screen_changed() {
    if (auto_scroller_->running() || drag_edge_ || extension_pending_ || quick_saving_) return;
    do_capture();
}

void ScrollCaptureWindow::toggle_auto_scroll() {
    if (drag_edge_ || extension_pending_) { toolbar->set_auto_scrolling(false); return; }
    if (auto_scroller_->running()) {
        auto_scroller_->stop();
        return;
    }
    if (!check_wheel_permission()) { toolbar->set_auto_scrolling(false); return; }
    const auto center = capture_rect.center();
    // With the wheel going to the focused window, focus is on this program after the
    // toolbar click, so the captured window is brought to the foreground first.
    if (wheel_follows_focus()) activate_window_at(center.x(), center.y());
    auto_scroller_->start(center, scroll_direction == "horizontal");
    toolbar->set_auto_scrolling(true);
    update();
    log_stitch(T("▶️ 开始自动滚动"));
}

void ScrollCaptureWindow::capture_pending_now() {
    cancel_edge();
    auto_scroller_->stop();
    auto_scroller_->flush();
    if (still_timer_.isActive()) flush_still();
    else do_capture();
    if constexpr (PAGES_SPRING_BACK) {
        if (stitcher_) stitcher_->settle();
    }
}

void ScrollCaptureWindow::on_auto_scroll_stopped(const QString &reason) {
    // Auto scrolling stopped because of it, so the reason shows at once.
    if (reason == "failed") show_pending_warning();
    if (toolbar) toolbar->set_auto_scrolling(false);
    update();
    log_stitch(T("⏹️ 自动滚动已停止: {reason}", {{"reason", reason}}));
}

void ScrollCaptureWindow::toggle_direction() {
    cancel_edge();
    auto_scroller_->stop();
    ++capture_generation_;
    save_failure_through_ = -1;
    core_rect_ = capture_rect;
    if (scroll_direction == "vertical") {
        scroll_direction = "horizontal";
        toolbar->update_direction("horizontal");
        log_stitch(T("🔄 切换到横向截图模式"));
    } else {
        scroll_direction = "vertical";
        toolbar->update_direction("vertical");
        log_stitch(T("🔄 切换到竖向截图模式"));
    }
    // A long image is stitched in one direction: switching starts a new one from the current view.
    stitcher_->restart();
    auto_scroller_->reset();
    screenshots = 0;
    latest_preview_ = QImage();
    latest_box_.reset();
    preview_direction_ = scroll_direction;
    can_extend_start_ = can_extend_end_ = false;
    do_capture();
    refresh_preview_panel();
    if (scroll_direction == "horizontal") start_keyboard_listener();
    else stop_keyboard_listener();
}

bool ScrollCaptureWindow::check_wheel_permission() {
    if (wheel_allowed()) return true;
    static QPointer<QDialog> open;
    if (!open) {
        open = show_modeless_warning_dialog(
            nullptr, tr_text("Accessibility Permission Needed"),
            tr_text("Scrolling the page for you needs the Accessibility permission. Allow jietuba in System Settings, then try again."), false,
            i18n_tr("Open System Settings", "CapturePermission"), [] { ask_for_wheel(); });
        // It may lie over the page being captured.
        set_window_exclude_from_capture(static_cast<quintptr>(open->winId()), true);
    }
    open->raise();
    open->activateWindow();
    return false;
}

void ScrollCaptureWindow::send_horizontal_scroll() {
    if (!check_wheel_permission()) return;
    // One WHEEL_DELTA to the right.
    const int amount = 1;
    inject_wheel(amount * 120, true);
    log_stitch(T("[OK] 发送横向滚动指令: 向右滚动 {amount} 格", {{"amount", amount}}));
}

void ScrollCaptureWindow::start_keyboard_listener() {
    if (!input_hub_) return;
    horizontal_scroll_key_pressed = false;
#ifdef Q_OS_MACOS
    shift_timer_.start(SHIFT_POLL_MS);
#endif
    input_hub_->native->watch_keys(INPUT_WATCHER, SHIFT_KEYS);
    log_stitch(T("[OK] 键盘监听器已启动（横向模式，按Shift触发）"));
}

void ScrollCaptureWindow::stop_keyboard_listener() {
    shift_timer_.stop();
    if (input_hub_) {
        input_hub_->native->unwatch_keys(INPUT_WATCHER);
        log_stitch(T("[OK] 键盘监听器已停止"));
    }
}

void ScrollCaptureWindow::on_key(const QString &watcher, int vk, bool pressed) {
    if (drag_edge_ || extension_pending_) return;
    if (watcher != INPUT_WATCHER || std::find(SHIFT_KEYS.begin(), SHIFT_KEYS.end(), static_cast<quint32>(vk)) == SHIFT_KEYS.end() ||
        scroll_direction != "horizontal")
        return;
    if (!pressed) {
        horizontal_scroll_key_pressed = false;
        return;
    }
    if (horizontal_scroll_key_pressed) return;
    horizontal_scroll_key_pressed = true;
    log_stitch(T("⌨️ 检测到Shift按下，往右滚一格"));
    send_horizontal_scroll();
}

void ScrollCaptureWindow::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    verify_window_position();
    // One event loop later every floating window goes to the top of TOPMOST, or the
    // taskbar (also HWND_TOPMOST) may cover them on first show.
    QTimer::singleShot(0, this, &ScrollCaptureWindow::raise_all_topmost);
    QTimer::singleShot(0, this, &ScrollCaptureWindow::drop_system_corners);
    // Delayed so the window is fully shown before the first capture.
    QTimer::singleShot(100, this, &ScrollCaptureWindow::capture_initial_screenshot);
}

void ScrollCaptureWindow::drop_system_corners() {
    drop_window_shadow(static_cast<quintptr>(winId()));
    if (preview_panel) drop_window_shadow(static_cast<quintptr>(preview_panel->winId()));
}

void ScrollCaptureWindow::raise_all_topmost() {
    raise_in_place(*this);
    if (toolbar) raise_in_place(*toolbar);
    if (preview_panel) raise_in_place(*preview_panel);
}

void ScrollCaptureWindow::verify_window_position() {
    const int window_x = x(), window_y = y();
    const QPoint window_center(window_x + python_floordiv(width(), 2), window_y + python_floordiv(height(), 2));
    QScreen *current_screen = QApplication::screenAt(window_center);
    if (!current_screen) current_screen = QApplication::primaryScreen();
    const auto screen_geometry = current_screen->geometry();

    log_stitch(T("窗口位置验证:"));
    log_stitch(T("   窗口位置: x={window_x}, y={window_y}", {{"window_x", window_x}, {"window_y", window_y}}));
    log_stitch(T("   窗口中心: x={cx}, y={cy}", {{"cx", window_center.x()}, {"cy", window_center.y()}}));
    log_stitch(T("   所在显示器: {current_screen}", {{"current_screen", screen_repr(current_screen)}}));
    log_stitch(T("   显示器范围: x={x_min}-{x_max}, y={y_min}-{y_max}",
                 {{"x_min", screen_geometry.x()},
                  {"x_max", screen_geometry.x() + screen_geometry.width()},
                  {"y_min", screen_geometry.y()},
                  {"y_max", screen_geometry.y() + screen_geometry.height()}}));

    // The screen holding the capture region's centre.
    const int capture_center_x = capture_rect.x() + python_floordiv(capture_rect.width(), 2);
    const int capture_center_y = capture_rect.y() + python_floordiv(capture_rect.height(), 2);
    const QPoint capture_center(capture_center_x, capture_center_y);
    QScreen *expected_screen = QApplication::screenAt(capture_center);
    log_stitch(T("   截图区域中心: x={capture_center_x}, y={capture_center_y}", {{"capture_center_x", capture_center_x}, {"capture_center_y", capture_center_y}}));
    log_stitch(T("   期望显示器: {expected_screen}", {{"expected_screen", screen_repr(expected_screen)}}));

    if (expected_screen && current_screen != expected_screen) {
        log_stitch(T("[WARN] 警告: 窗口显示在显示器 {screen_name}，但截图区域在不同的显示器", {{"screen_name", current_screen->name()}}));
        QScreen *target_screen = QApplication::screenAt(capture_center);
        if (!target_screen) target_screen = QApplication::primaryScreen();
        const auto target_geometry = target_screen->geometry();
        // border_width = 3
        const int relative_x = capture_rect.x() - 3, relative_y = capture_rect.y() - 3;
        if (relative_x >= target_geometry.x() && relative_y >= target_geometry.y() && relative_x + width() <= target_geometry.x() + target_geometry.width() &&
            relative_y + height() <= target_geometry.y() + target_geometry.height()) {
            log_stitch(T("[FIX] 尝试移动窗口到正确位置: x={relative_x}, y={relative_y}", {{"relative_x", relative_x}, {"relative_y", relative_y}}));
            move(relative_x, relative_y);
            raise();
            activateWindow();
        } else {
            log_stitch(T("[WARN] 无法移动窗口到目标位置，可能会超出显示器边界"));
        }
    } else {
        log_stitch(T("[OK] 窗口位置正确"));
    }
}

void ScrollCaptureWindow::force_fix_window_position() {
    if (!isVisible()) {
        log_stitch(T("[WARN] 检测到窗口不可见，强制显示"));
        show();
        raise();
        activateWindow();
        return;
    }
    const auto window_rect = geometry();
    bool visible_on_any_screen = false;
    for (auto *screen_obj : QApplication::screens())
        if (screen_obj->geometry().intersects(window_rect)) {
            visible_on_any_screen = true;
            break;
        }
    if (!visible_on_any_screen) {
        log_stitch(T("🚨 检测到窗口在所有显示器外，执行强制修复..."));
        const QPoint capture_center(capture_rect.x() + python_floordiv(capture_rect.width(), 2), capture_rect.y() + python_floordiv(capture_rect.height(), 2));
        QScreen *target_screen = QApplication::screenAt(capture_center);
        if (!target_screen) {
            target_screen = QApplication::primaryScreen();
            log_stitch(T("[WARN] 截图区域不在任何显示器内，使用主显示器"));
        }
        const auto target_geometry = target_screen->geometry();
        // Moves the window to the centre of the target screen.
        const int new_x = target_geometry.x() + python_floordiv(target_geometry.width() - width(), 2);
        const int new_y = target_geometry.y() + python_floordiv(target_geometry.height() - height(), 2);
        log_stitch(T("[FIX] 强制移动窗口到显示器 {target_screen} 中央: x={new_x}, y={new_y}",
                     {{"target_screen", screen_repr(target_screen)}, {"new_x", new_x}, {"new_y", new_y}}));
        move(new_x, new_y);
        raise();
        activateWindow();
        // The title tells the user what happened.
        setWindowTitle(tr_text("Long screenshot - window position corrected"));
    } else {
        log_stitch(T("[OK] 窗口位置验证通过"));
    }
}

void ScrollCaptureWindow::capture_initial_screenshot() {
    log_stitch(T("🎬 截取初始截图（第1张）..."));
    do_capture();
    log_stitch(T("   初始截图完成，当前共 {count} 张", {{"count", screenshots}}));
    // Not started when cancelled within 100 ms of showing.
    if (stitcher_) change_watch_->start();
}

void ScrollCaptureWindow::exclude_overlapping_ui(bool exclude) {
    // Only the panel counts: the rest of the preview strip is transparent and never shows in a capture.
    const std::pair<QWidget *, QRect> windows[] = {
        {toolbar, toolbar ? toolbar->geometry() : QRect()},
        {preview_panel.data(), preview_panel ? preview_panel->panel_geometry() : QRect()},
    };
    for (const auto &[widget, rect] : windows)
        if (widget && widget->isVisible() && rect.intersects(capture_rect)) set_window_exclude_from_capture(static_cast<quintptr>(widget->winId()), exclude);
}

QImage ScrollCaptureWindow::grab_capture_rect(const QRect &rect) {
    if (use_hdr_) {
        try {
            return grab_region_hdr(rect);
        } catch (const std::exception &e) {
            use_hdr_ = false;
            log_stitch(T("HDR 截图失败，本次长截图改用 GDI: {error}", {{"error", QString::fromUtf8(e.what())}}), true);
        }
    }
#ifdef Q_OS_MACOS
    return mac::capture_region(rect);
#else
    // The screen holding the capture region.
    const QPoint center_point = rect.center();
    QScreen *screen_obj = QGuiApplication::screenAt(center_point);
    if (!screen_obj) {
        log_stitch(T("[WARN] 截图区域不在任何显示器范围内，使用主显示器"), true);
        screen_obj = QGuiApplication::primaryScreen();
    }
    const auto screen_geometry = screen_obj->geometry();
    // Virtual-desktop coordinates to coordinates relative to the target screen.
    const int relative_x = rect.x() - screen_geometry.x();
    const int relative_y = rect.y() - screen_geometry.y();
    const auto pixmap = screen_obj->grabWindow(0, relative_x, relative_y, rect.width(), rect.height());
    if (pixmap.isNull()) return {};
    return pixmap.toImage();
#endif
}

std::optional<GrabbedFrame> ScrollCaptureWindow::grab_frame() { return grab_frame(capture_rect, false); }

std::optional<GrabbedFrame> ScrollCaptureWindow::grab_frame(const QRect &rect, bool exclude_frame) {
    // The drag preview may cover previously unseen pixels. Exclude all our windows
    // and wait for composition before the one-shot grab, including shadows.
    std::vector<QWidget *> excluded;
    const auto restore = qScopeGuard([&] {
        for (auto *widget : excluded) set_window_exclude_from_capture(quintptr(widget->winId()), false);
    });
    if (exclude_frame) {
        for (QWidget *widget : {static_cast<QWidget *>(this), static_cast<QWidget *>(toolbar), static_cast<QWidget *>(preview_panel.data())}) {
            if (!widget || !widget->isVisible()) continue;
            if (!set_window_exclude_from_capture(quintptr(widget->winId()), true)) return std::nullopt;
            excluded.push_back(widget);
        }
        wait_for_composition();
    }
    // Before grabbing: exclude UI windows overlapping the region.
    exclude_overlapping_ui(true);
    std::optional<GrabbedFrame> result;
    try {
        const auto qimage = grab_capture_rect(rect);
        if (qimage.isNull()) {
            log_stitch(T("[ERROR] 截图失败"), true);
        } else {
            const auto image = qimage.convertToFormat(QImage::Format_RGB32);
            GrabbedFrame frame{QByteArray(), image.width(), image.height()};
            frame.bgra.reserve(static_cast<qsizetype>(frame.width) * frame.height * 4);
            for (int y = 0; y < frame.height; ++y) frame.bgra.append(reinterpret_cast<const char *>(image.constScanLine(y)), frame.width * 4);
            result = std::move(frame);
        }
    } catch (const std::exception &e) {
        log_stitch(T("[ERROR] 截图时出错: {e}", {{"e", QString::fromUtf8(e.what())}}), true);
    }
    // Done: UI windows may be captured again.
    exclude_overlapping_ui(false);
    return result;
}

std::optional<int> ScrollCaptureWindow::submit_frame(const std::optional<GrabbedFrame> &frame) {
    if (!stitcher_ || !frame) return std::nullopt;
    screenshots += 1;
    // The scroll direction before this frame is unknown; stitching follows the latest movement.
    stitcher_->submit(stitch_frame(*frame, capture_rect));
    if constexpr (PAGES_SPRING_BACK) rest_timer_.start(REST_MS);
    return screenshots;
}

StitchFrame ScrollCaptureWindow::stitch_frame(const GrabbedFrame &frame, const QRect &rect) const {
    StitchFrame result;
    result.bgra = frame.bgra;
    result.width = frame.width;
    result.height = frame.height;
    result.index = screenshots;
    result.scroll_direction = scroll_direction;
    const bool horizontal = scroll_direction == "horizontal";
    result.leading = qRound((horizontal ? core_rect_.left() - rect.left() : core_rect_.top() - rect.top()) * pixel_ratio_);
    result.trailing = qRound((horizontal ? rect.right() - core_rect_.right() : rect.bottom() - core_rect_.bottom()) * pixel_ratio_);
    result.generation = capture_generation_;
    return result;
}

std::optional<int> ScrollCaptureWindow::do_capture() {
    if (!stitcher_ || drag_edge_ || extension_pending_ || quick_saving_) return std::nullopt;
    return submit_frame(grab_frame());
}

void ScrollCaptureWindow::capture_when_still(std::function<void(std::optional<int>)> done) {
    if (done) still_callbacks_.push_back(std::move(done));
    if (still_timer_.isActive()) return;
    still_frame_ = stitcher_ ? grab_frame() : std::nullopt;
    if (!still_frame_) {
        finish_still(std::nullopt);
        return;
    }
    still_tries_ = 1;
    still_timer_.start(STILL_CHECK_MS);
}

void ScrollCaptureWindow::check_still() {
    auto frame = grab_frame();
    if (!frame) {
        still_frame_.reset();
        finish_still(std::nullopt);
        return;
    }
    still_tries_ += 1;
    const bool still = still_frame_ && frame->bgra == still_frame_->bgra && !blank(*frame, scroll_direction == "horizontal");
    if (still || still_tries_ >= STILL_CHECK_TRIES) {
        still_frame_.reset();
        finish_still(submit_frame(frame));
    } else {
        still_frame_ = std::move(frame);
        still_timer_.start(STILL_CHECK_MS);
    }
}

void ScrollCaptureWindow::finish_still(std::optional<int> index) {
    auto callbacks = std::move(still_callbacks_);
    still_callbacks_.clear();
    for (auto &done : callbacks) done(index);
}

void ScrollCaptureWindow::flush_still() {
    if (still_timer_.isActive()) {
        still_timer_.stop();
        still_frame_.reset();
        finish_still(do_capture());
    }
}

void ScrollCaptureWindow::on_frame_stitched(const FrameResult &result) {
    // A stitched frame, already on the GUI thread.
    if (!stitcher_ || result.generation != capture_generation_) return;
    can_extend_start_ = result.ok && result.can_extend_start;
    can_extend_end_ = result.ok && result.can_extend_end;
    if (result.ok) {
        toolbar->set_result_size(result.size->first, result.size->second);
        log_stitch(T("📸 第 {screenshot_count} 张 → 拼接结果: {w}x{h}", {{"screenshot_count", result.index}, {"w", result.width}, {"h", result.height}}));
        stitch_failing_ = false;
        // A reply queued before quick-save failure may update the preview, but not hide that failure.
        if (result.index > save_failure_through_) clear_preview_warning();
    } else if (result.error) {
        log_stitch(T("[WARN] 第 {screenshot_count} 张拼接出错: {e}", {{"screenshot_count", result.index}, {"e", *result.error}}), true);
        handle_stitch_failure(tr_text("Stitching failed"), true);
    } else {
        if (!stitch_failing_) log_stitch(T("[WARN] 第 {screenshot_count} 张拼接失败，未找到重叠区域", {{"screenshot_count", result.index}}));
        handle_stitch_failure(tr_text("Couldn't join. Scroll back a little."));
    }
    if (!result.preview.isNull()) take_preview(result);
    refresh_preview_panel();
    auto_scroller_->on_frame(result);
}

void ScrollCaptureWindow::take_preview(const FrameResult &result) {
    latest_preview_ = result.preview;
    latest_preview_.setDevicePixelRatio(pixel_ratio_);
    latest_box_ = result.box;
    preview_direction_ = result.scroll_direction;
}

void ScrollCaptureWindow::crop(const QString &side) {
    if (!stitcher_) return;
    capture_pending_now();
    stitcher_->crop(side);
}

void ScrollCaptureWindow::on_cropped(const FrameResult &result) {
    // Cropped in the background, already on the GUI thread.
    if (!stitcher_ || result.generation != capture_generation_) return;
    if (!result.ok) {
        log_stitch(T("[WARN] 裁剪出错: {e}", {{"e", result.error.value_or(QString("None"))}}), true);
        return;
    }
    can_extend_start_ = result.can_extend_start;
    can_extend_end_ = result.can_extend_end;
    log_stitch(T("✂️ 裁剪后: {w}x{h}", {{"w", result.width}, {"h", result.height}}));
    toolbar->set_result_size(result.size->first, result.size->second);
    take_preview(result);
    refresh_preview_panel();
    auto_scroller_->on_frame(result);
}

QImage ScrollCaptureWindow::export_result() {
    // Waits for submitted frames, then takes the whole image with orientation restored.
    if (!stitcher_) return stitched_result;
    stitched_result = stitcher_->export_image();
    return stitched_result;
}

std::optional<Qt::Edge> ScrollCaptureWindow::edge_at(const QPoint &position) const {
    if (!stitcher_ || extension_pending_ || quick_saving_) return std::nullopt;
    if (scroll_direction == "vertical") {
        if (can_extend_start_ && position.y() < 3) return Qt::TopEdge;
        if (can_extend_end_ && position.y() >= height() - 3) return Qt::BottomEdge;
    } else {
        if (can_extend_start_ && position.x() < 3) return Qt::LeftEdge;
        if (can_extend_end_ && position.x() >= width() - 3) return Qt::RightEdge;
    }
    return std::nullopt;
}

void ScrollCaptureWindow::set_frame_rect(const QRect &rect) {
    transparent_area->setFixedSize(rect.size());
    // Recompute the old layout minimum before shrinking a cancelled preview.
    layout()->activate();
    setGeometry(rect.adjusted(-3, -3, 3, 3));
}

void ScrollCaptureWindow::mousePressEvent(QMouseEvent *event) {
    const auto edge = edge_at(event->position().toPoint());
    if (event->button() != Qt::LeftButton || !edge) { QWidget::mousePressEvent(event); return; }
    drag_edge_ = edge;
    sync_mouse_capture();
    edge_start_ = event->globalPosition().toPoint();
    edge_start_rect_ = edge_preview_rect_ = capture_rect;
    auto_scroller_->cancel();
    change_watch_->stop();
    still_timer_.stop();
    still_frame_.reset();
    finish_still(std::nullopt);
    position_fix_timer_.stop();
    setFocus(Qt::MouseFocusReason);
    grabMouse();
    event->accept();
}

void ScrollCaptureWindow::preview_edge(const QPoint &position) {
    if (!drag_edge_) return;
    QRect desktop;
    for (auto *screen : QApplication::screens()) desktop = desktop.united(screen->geometry());
    const auto delta = position - edge_start_;
    auto rect = edge_start_rect_;
    switch (*drag_edge_) {
    case Qt::TopEdge: rect.setTop(std::clamp(rect.top() + delta.y(), desktop.top(), rect.top())); break;
    case Qt::BottomEdge: rect.setBottom(std::clamp(rect.bottom() + delta.y(), rect.bottom(), desktop.bottom())); break;
    case Qt::LeftEdge: rect.setLeft(std::clamp(rect.left() + delta.x(), desktop.left(), rect.left())); break;
    case Qt::RightEdge: rect.setRight(std::clamp(rect.right() + delta.x(), rect.right(), desktop.right())); break;
    }
    edge_preview_rect_ = rect;
    set_frame_rect(rect);
}

void ScrollCaptureWindow::mouseMoveEvent(QMouseEvent *event) {
    if (drag_edge_) preview_edge(event->globalPosition().toPoint());
    else setCursor(edge_at(event->position().toPoint()) ? (scroll_direction == "horizontal" ? Qt::SizeHorCursor : Qt::SizeVerCursor) : Qt::ArrowCursor);
    QWidget::mouseMoveEvent(event);
}

void ScrollCaptureWindow::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton || !drag_edge_) { QWidget::mouseReleaseEvent(event); return; }
    preview_edge(event->globalPosition().toPoint());
    drag_edge_.reset();
    releaseMouse();
    extension_pending_ = true;
    const auto request = ++extension_request_;
    if (edge_preview_rect_ == capture_rect) { cancel_edge(); return; }
    const auto frame = grab_frame(edge_preview_rect_, true);
    if (!frame) {
        cancel_edge();
        show_preview_warning(tr_text("Couldn't extend. Keep the page still."));
        return;
    }
    stitcher_->prepare_extension(stitch_frame(*frame, edge_preview_rect_), request);
    event->accept();
}

void ScrollCaptureWindow::cancel_edge(bool resume) {
    if (!drag_edge_ && !extension_pending_) return;
    if (QWidget::mouseGrabber() == this) releaseMouse();
    if (stitcher_) stitcher_->discard_extension(extension_request_);
    ++extension_request_;
    drag_edge_.reset();
    extension_pending_ = false;
    set_frame_rect(capture_rect);
    if (resume && stitcher_) change_watch_->start();
    sync_mouse_capture();
}

void ScrollCaptureWindow::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Escape && (drag_edge_ || extension_pending_)) {
        cancel_edge();
        event->accept();
    } else QWidget::keyPressEvent(event);
}

void ScrollCaptureWindow::on_extension_ready(quint64 request, bool ok) {
    if (!stitcher_ || !extension_pending_ || request != extension_request_) return;
    // The candidate has not changed the stitcher yet. This short commit runs only
    // for the live GUI request; older queued replies cannot overwrite a newer view.
    auto result = ok ? stitcher_->commit_extension(request, capture_generation_ + 1) : FrameResult{};
    if (!result.ok) {
        cancel_edge();
        show_preview_warning(tr_text("Couldn't extend. Keep the page still."));
        return;
    }
    ++capture_generation_;
    extension_pending_ = false;
    capture_rect = edge_preview_rect_;
    set_frame_rect(capture_rect);
    delete change_watch_;
    change_watch_ = new ChangeWatch(capture_rect, {}, this);
    connect(change_watch_, &ChangeWatch::changed, this, &ScrollCaptureWindow::on_screen_changed, Qt::QueuedConnection);
    on_frame_stitched(result);
    change_watch_->start();
    sync_mouse_capture();
}

void ScrollCaptureWindow::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    // A translucent border at the window edge, outside the capture region; green while auto scrolling.
    const QColor color = auto_scroller_ && auto_scroller_->running() ? QColor(82, 196, 26) : QColor(0, 120, 215);
    painter.setPen(QPen(color, 3));
    // The window is capture_rect plus a 3 px border on each side.
    painter.drawRect(QRect(1, 1, width() - 2, height() - 2));
    painter.end();
}

void ScrollCaptureWindow::moveEvent(QMoveEvent *event) {
    QWidget::moveEvent(event);
    position_preview_panel();
    position_floating_toolbar();
}

void ScrollCaptureWindow::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    position_preview_panel();
    position_floating_toolbar();
}

void ScrollCaptureWindow::on_finish() {
    log_stitch(T("[OK] 完成长截图，共 {count} 张图片", {{"count", screenshots}}), true);
    capture_pending_now();
    const auto image = result_qimage();
    // Writing the clipboard turns the long image into a bitmap and PNG, which can take a
    // second or two, so every long screenshot window closes first. The application is held until the
    // delivery has started, which then holds it itself: these windows may be the last ones.
    const QEventLoopLocker hold;
    cleanup();
    hide();
    if (image.isNull()) log_stitch(T("[WARN] 没有拼接结果，跳过保存"));
    else deliver_screenshot(image, config_manager, true, "capture", file_prefix());
    emit finished();
    close();
}

QString ScrollCaptureWindow::file_prefix() const {
    return scroll_direction == "horizontal" ? "long_horizontal" : "long_vertical";
}

QImage ScrollCaptureWindow::result_qimage() {
    const auto result = export_result();
    if (result.isNull()) return {};
    // A very long image may run out of memory; the window still has to finish.
    auto rgb = result.convertToFormat(QImage::Format_RGB888);
    if (rgb.isNull()) {
        log_stitch(T("[ERROR] 复制到剪贴板失败: {e}", {{"e", QString("MemoryError")}}));
        return {};
    }
    rgb.setDevicePixelRatio(pixel_ratio_);
    return as_pixels(std::move(rgb));
}

void ScrollCaptureWindow::on_pin() {
    log_stitch(T("钉图长截图结果..."));
    capture_pending_now();
    if (!config_manager) {
        log_stitch(T("[ERROR] config_manager 未设置，无法创建钉图"));
        return;
    }
    const auto image = result_qimage();
    if (image.isNull()) {
        log_stitch(T("[WARN] 没有拼接结果，无法钉图"));
        return;
    }
    pin_and_close(image);
}

PinWindow *ScrollCaptureWindow::pin_and_close(const QImage &image) {
    // The pin is centred on the long screenshot region.
    QImage pinned = image;
    pinned.setDevicePixelRatio(pixel_ratio_);
    const auto center = capture_rect.center();
    const QSize size = size_on_screen(pinned);
    const QPoint position(center.x() - python_floordiv(size.width(), 2), center.y() - python_floordiv(size.height(), 2));
    PinWindow *pin = nullptr;
    try {
        pin = PinManager::instance()->create_pin(pinned, position, config_manager);
    } catch (const std::exception &e) {
        log_stitch(T("[ERROR] 创建钉图失败: {e}", {{"e", QString::fromUtf8(e.what())}}));
        return nullptr;
    }
    log_debug(T("钉图已创建，位置: ({pin_x}, {pin_y})", {{"pin_x", position.x()}, {"pin_y", position.y()}}), MODULE_TAG);
    cleanup();
    hide();
    deliver_screenshot(image, config_manager, false, "pin", file_prefix());
    emit finished();
    close();
    return pin;
}

void ScrollCaptureWindow::on_text_recognize() {
    capture_pending_now();
    const auto image = result_qimage();
    if (image.isNull()) {
        log_stitch(T("[WARN] 没有拼接结果，无法识别文字"));
        return;
    }
    const auto anchor = capture_rect;
    const bool copy_directly = config_manager && config_manager->get_ocr_copy_directly_enabled();
    cleanup();
    hide();
    if (copy_directly) copy_text_recognition(image);
    else show_text_recognition(image, anchor);
    emit finished();
    close();
}

void ScrollCaptureWindow::on_translate() {
    if (!config_manager || config_manager->get_screenshot_translate_mode() == "compare") on_translate_compare();
    else on_translate_overlay();
}

void ScrollCaptureWindow::on_translate_compare() {
    capture_pending_now();
    const auto image = result_qimage();
    if (image.isNull()) {
        log_stitch(T("[WARN] 没有拼接结果，无法翻译"));
        show_preview_warning(tr_text("Nothing to translate yet"));
        return;
    }
    // Read before the window closes.
    const auto params = config_manager ? config_manager->get_translation_request_params() : QVariantMap();
    cleanup();
    hide();
    TranslationManager::instance()->translate_from_image(QPixmap::fromImage(image), params);
    emit finished();
    close();
}

void ScrollCaptureWindow::on_translate_overlay() {
    capture_pending_now();
    const auto image = result_qimage();
    if (image.isNull()) {
        log_stitch(T("[WARN] 没有拼接结果，无法翻译"));
        show_preview_warning(tr_text("Nothing to translate yet"));
        return;
    }
    log_stitch(T("🌐 长截图钉出后覆盖翻译: {width}x{height}", {{"width", image.width()}, {"height", image.height()}}));
    // Pinned at once and translated on the pin: the long screenshot ends without waiting, and a
    // translation that fails leaves the pin to try again.
    if (auto *pin = pin_and_close(image)) pin->start_overlay_translation();
}

void ScrollCaptureWindow::on_save() {
    capture_pending_now();
    const auto image = result_qimage();
    if (image.isNull()) {
        log_stitch(T("[WARN] 没有拼接结果，跳过保存"));
        return;
    }
    const auto base_name = file_names::stem(*(config_manager ? config_manager : get_tool_settings_manager()), file_names::LongScreenshot, file_prefix());
    ToolSettingsManager *config = config_manager ? config_manager : get_tool_settings_manager();
    // The save window runs once this click has returned, owning nothing of the closing window. The application
    // is held meanwhile, from before this window hides: it may be the last one.
    auto hold = std::make_shared<QEventLoopLocker>();
    cleanup();
    hide();
    QTimer::singleShot(0, qApp, [hold, image, base_name, config] {
        save_image_interactively(nullptr, image, base_name, config, std::make_shared<SaveService>(*config));
    });
    emit finished();
    close();
}

void ScrollCaptureWindow::on_cancel() {
    log_stitch(T("[ERROR] 取消长截图"), true);
    screenshots = 0;
    cleanup();
    emit cancelled();
    close();
}

void ScrollCaptureWindow::on_quick_save() {
    if (quick_saving_ || !stitcher_) return;
    capture_pending_now();
    const auto image = result_qimage();
    if (image.isNull()) return;
    auto *config = config_manager ? config_manager : get_tool_settings_manager();
    quick_saving_ = true;
    change_watch_->stop();
    toolbar->setEnabled(false);
    sync_mouse_capture();
    const QPointer<ScrollCaptureWindow> guard(this);
    std::optional<QString> path;
    try {
        const auto how = DirectSave::quick(*config);
        path = SaveService(*config).save_qimage_async(image, how.folder, file_prefix(), "", how.format, how.options, [guard](bool ok, QString path) {
            QMetaObject::invokeMethod(qApp, [guard, ok, path] {
                if (!guard || !guard->stitcher_) return;
                guard->quick_saving_ = false;
                if (ok) {
                    guard->cleanup();
                    emit guard->finished();
                    guard->close();
                    show_toast(i18n_tr("Saved: %1", "Action").replace("%1", QFileInfo(path).fileName()));
                } else {
                    guard->toolbar->setEnabled(true);
                    guard->save_failure_through_ = guard->screenshots;
                    guard->show_preview_warning(i18n_tr("Save Failed", "Action"));
                    guard->change_watch_->start();
                    guard->sync_mouse_capture();
                }
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception &e) { log_exception(e, "LongScreenshot"); }
    if (!path) {
        quick_saving_ = false;
        toolbar->setEnabled(true);
        change_watch_->start();
        sync_mouse_capture();
        save_failure_through_ = screenshots;
        show_preview_warning(i18n_tr("Save Failed", "Action"));
    }
}

void ScrollCaptureWindow::cleanup() {
    qApp->removeEventFilter(this);
    cancel_edge(false);
    ++capture_generation_;
    if (change_watch_) change_watch_->stop();
    if (auto_scroller_) auto_scroller_->cancel();
    screenshots = 0;
    stitched_result = QImage();

    auto *stitcher = stitcher_;
    stitcher_ = nullptr;
    if (stitcher) stitcher->close();
    latest_preview_ = QImage();
    latest_box_.reset();

    if (toolbar) {
        toolbar->close();
        log_stitch(T("[OK] 浮动工具栏已关闭"));
    }
    if (preview_panel) {
        preview_panel->close();
        log_stitch(T("[OK] 预览面板已关闭"));
        preview_panel = nullptr;
    }
    still_timer_.stop();
    still_callbacks_.clear();
    warning_timer_.stop();
    position_fix_timer_.stop();
    rest_timer_.stop();
    pointer_timer_.stop();
    shift_timer_.stop();

    auto hub = input_hub_;
    input_hub_ = nullptr;
    if (hub) {
        hub->native->capture_mouse(mouse_watcher_, std::nullopt);
        disconnect(mouse_connection_);
        disconnect(key_connection_);
        hub->native->unwatch_keys(INPUT_WATCHER);
    }
}

void ScrollCaptureWindow::closeEvent(QCloseEvent *event) {
    cleanup();
    QWidget::closeEvent(event);
}
}
