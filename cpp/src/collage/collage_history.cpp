#include "collage/collage_history.h"
#include "clipboard/core/manager.h"
#include "collage/collage_thumb.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "ui/fluent_lite/fluent_lite.h"
#include <QGridLayout>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QVBoxLayout>

namespace jietuba {
namespace {
QString tr_history(const char *text) { return i18n_tr(text, "CollageHistory"); }

constexpr int POPUP_COLUMNS = 3;
constexpr int POPUP_TILE_WIDTH = 116;
constexpr int POPUP_TILE_HEIGHT = 76;
constexpr int TILE_RADIUS = 6;
}

namespace collage {
namespace {
QImage decode_thumbnail(const QString &data_url) {
    if (!data_url.startsWith("data:image")) return {};
    QImage image;
    image.loadFromData(QByteArray::fromBase64(data_url.mid(data_url.indexOf(u',') + 1).toLatin1()));
    return image;
}
}

HistorySource clipboard_history_source() {
    HistorySource source;
    source.available = [] { return get_tool_settings_manager()->get_clipboard_enabled() && clipboard::ClipboardManager::instance().is_available(); };
    source.recent = [](int limit) {
        QList<HistoryImage> images;
        for (const auto &item : clipboard::ClipboardManager::instance().get_history(0, limit, std::nullopt, clipboard::FilterRule::of_kind("image"))) {
            if (item.content_type != "image" || !item.thumbnail) continue;
            const QImage thumb = decode_thumbnail(*item.thumbnail);
            if (thumb.isNull()) continue;
            images.append({item.id, thumb, item.created_at, item.source_app.value_or(QString())});
        }
        return images;
    };
    source.full = [](qint64 id) {
        auto &manager = clipboard::ClipboardManager::instance();
        const auto item = manager.get_item(id);
        if (!item || item->content_type != "image" || !item->image_id || item->image_id->isEmpty()) return QImage();
        // 完整图片，不是缩略图。
        const auto bytes = manager.get_image_data(*item->image_id);
        return bytes ? QImage::fromData(*bytes) : QImage();
    };
    return source;
}
}

CollageHistoryTile::CollageHistoryTile(const collage::HistoryImage &item, const QSize &size, QWidget *parent) : QAbstractButton(parent), id_(item.id) {
    setFixedSize(size);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    thumb_ = collage::cover_thumb(item.thumb, (QSizeF(size) * devicePixelRatioF()).toSize());
    const QString when = item.when.isValid() ? QLocale::system().toString(item.when, QLocale::ShortFormat) : QString();
    setToolTip(item.source_app.isEmpty() ? when : when + "  " + item.source_app);
}

void CollageHistoryTile::set_added(bool added) {
    if (added_ == added) return;
    added_ = added;
    update();
}

void CollageHistoryTile::enterEvent(QEnterEvent *) { update(); }
void CollageHistoryTile::leaveEvent(QEvent *) { update(); }

void CollageHistoryTile::paintEvent(QPaintEvent *) {
    const auto &t = ui_tokens(this);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor accent = collage_accent(this);
    const double radius = dialog_scaled_f(TILE_RADIUS);
    collage::paint_rounded_image(painter, QRectF(rect()), radius, thumb_, thumb_.rect(), css_color(t.control_border_bottom));
    if (underMouse()) {
        const double ring = dialog_scaled_f(2);
        painter.setPen(QPen(accent, ring));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(QRectF(rect()).adjusted(ring / 2, ring / 2, -ring / 2, -ring / 2), radius, radius);
    }
    if (!added_) return;
    const double edge = dialog_scaled_f(18);
    const QRectF disc(width() - edge - dialog_scaled(5), height() - edge - dialog_scaled(5), edge, edge);
    painter.setPen(QPen(QColor(Qt::white), dialog_scaled_f(1.0)));
    painter.setBrush(accent);
    painter.drawEllipse(disc);
    painter.setPen(QPen(QColor(Qt::white), dialog_scaled_f(1.7), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    const QPointF center = disc.center();
    const double unit = edge / 18;
    painter.drawPolyline(QList<QPointF>{center + QPointF(-3.8, 0.2) * unit, center + QPointF(-1.0, 3.0) * unit, center + QPointF(4.0, -2.8) * unit});
}

CollageHistoryGrid::CollageHistoryGrid(int columns, const QSize &tile, QWidget *parent) : QWidget(parent), columns_(columns), tile_(tile), spacing_(dialog_scaled(10)) {}

void CollageHistoryGrid::set_items(const QList<collage::HistoryImage> &items) {
    QList<qint64> ids;
    for (const auto &item : items) ids << item.id;
    if (ids == ids_) return;
    // 已有的格子留着，只建新来的；格子可能正在处理自己的点击，删也推到事件之后。
    QHash<qint64, CollageHistoryTile *> old;
    for (auto *tile : tiles_) old.insert(tile->id(), tile);
    ids_ = ids;
    tiles_.clear();
    for (const auto &item : items) {
        auto *tile = old.take(item.id);
        if (!tile) {
            tile = new CollageHistoryTile(item, tile_, this);
            connect(tile, &QAbstractButton::clicked, this, [this, id = item.id] { emit chosen(id); });
        }
        tiles_.append(tile);
    }
    for (auto *tile : old) {
        tile->hide();
        tile->deleteLater();
    }
    arrange();
}

void CollageHistoryGrid::set_added(const QSet<qint64> &ids) {
    for (auto *tile : tiles_) tile->set_added(ids.contains(tile->id()));
}

void CollageHistoryGrid::set_max_rows(int rows) {
    if (max_rows_ == rows) return;
    max_rows_ = rows;
    arrange();
}

void CollageHistoryGrid::arrange() {
    int shown = int(tiles_.size());
    if (max_rows_ > 0) shown = std::min(shown, max_rows_ * columns_);
    // 不满一行时按实际张数收窄，好让外面把它居中。
    const int across = std::min(shown, columns_);
    const int rows = across > 0 ? (shown + columns_ - 1) / columns_ : 0;
    for (int i = 0; i < tiles_.size(); ++i) {
        tiles_[i]->move((i % columns_) * (tile_.width() + spacing_), (i / columns_) * row_height());
        tiles_[i]->setVisible(i < shown);
    }
    setFixedSize(std::max(0, across * (tile_.width() + spacing_) - spacing_), std::max(0, rows * row_height() - spacing_));
}

CollageAddPopup::CollageAddPopup(QWidget *parent) : CollagePopup(parent) {
    auto *layout = new QVBoxLayout(body());
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(dialog_scaled(12));
    auto *title = new BodyLabel(tr_history("Clipboard images"), body());
    QFont font = title->font();
    font.setBold(true);
    title->setFont(font);
    layout->addWidget(title);
    grid_ = new CollageHistoryGrid(POPUP_COLUMNS, QSize(dialog_scaled(POPUP_TILE_WIDTH), dialog_scaled(POPUP_TILE_HEIGHT)), body());
    layout->addWidget(grid_);
    files_ = new PushButton(tr_history("Choose files..."), body());
    // 图不满一行时弹层也不收窄。
    files_->setMinimumWidth(POPUP_COLUMNS * dialog_scaled(POPUP_TILE_WIDTH) + (POPUP_COLUMNS - 1) * dialog_scaled(10));
    layout->addWidget(files_);
    connect(files_, &QPushButton::clicked, this, [this] {
        hide();
        emit files_requested();
    });
}
}
