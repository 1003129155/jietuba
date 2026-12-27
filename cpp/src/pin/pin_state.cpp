#include "pin/pin_state.h"
#include <QDataStream>
#include <QIODevice>
#include <algorithm>

namespace jietuba {
namespace {
const QByteArray MAGIC = "JTPIN";
constexpr quint8 VERSION = 1;
constexpr auto STREAM_VERSION = QDataStream::Qt_6_0;
// At least this much of a side has to show, or all of a shorter one.
constexpr int GRAB_SIDE = 40;

QVariantMap to_values(const PinPlacement &placement) {
    QVariantMap values{{"position", placement.position}, {"scale", placement.scale},   {"rotation", placement.rotation}, {"flip_h", placement.flip_h},
                       {"flip_v", placement.flip_v},     {"opacity", placement.opacity}, {"on_top", placement.on_top},     {"locked", placement.locked},
                       {"border", placement.border},     {"annotations_hidden", placement.annotations_hidden}};
    if (placement.click_through_opacity) values["click_through_opacity"] = *placement.click_through_opacity;
    if (const auto &thumbnail = placement.thumbnail) {
        values["thumbnail"] = thumbnail->shown;
        values["thumbnail_center"] = thumbnail->center;
        if (thumbnail->region) values["thumbnail_region"] = *thumbnail->region;
    }
    return values;
}

PinPlacement placement_from(const QVariantMap &values) {
    PinPlacement placement;
    placement.position = values.value("position").toPoint();
    placement.scale = values.value("scale", 1.0).toDouble();
    placement.rotation = values.value("rotation").toInt();
    placement.flip_h = values.value("flip_h").toBool();
    placement.flip_v = values.value("flip_v").toBool();
    placement.opacity = values.value("opacity", 1.0).toDouble();
    if (values.contains("click_through_opacity")) placement.click_through_opacity = values.value("click_through_opacity").toDouble();
    placement.on_top = values.value("on_top", true).toBool();
    placement.locked = values.value("locked").toBool();
    placement.border = values.value("border", true).toBool();
    placement.annotations_hidden = values.value("annotations_hidden").toBool();
    if (const auto shown = values.value("thumbnail").toRect(); !shown.isEmpty()) {
        placement.thumbnail = PinThumbnail{shown, values.value("thumbnail_center").toPointF(), std::nullopt};
        if (values.contains("thumbnail_region")) placement.thumbnail->region = values.value("thumbnail_region").toRectF();
    }
    return placement;
}
}

QByteArray PinState::to_bytes() const {
    const QVariantMap values{{"kind", int(kind)},       {"placement", to_values(placement)}, {"raised", raised},       {"media", media},
                             {"dpr", device_pixel_ratio}, {"text", text},                    {"html", html},           {"formatted", formatted},
                             {"files", files},          {"card_size", card_size},            {"animation_path", animation_path},
                             {"image_size", image_size}, {"next_number", next_number}};
    QByteArray body;
    QDataStream fields(&body, QIODevice::WriteOnly);
    fields.setVersion(STREAM_VERSION);
    fields << values << records_to_bytes(items, QRectF(QPointF(0, 0), QSizeF(image_size)));
    QByteArray bytes = MAGIC;
    bytes.append(char(VERSION));
    // Its checksum also tells a damaged file.
    return bytes + qCompress(body, 1);
}

PinStateRead read_pin_state(const QByteArray &bytes, PinState &state) {
    if (!bytes.startsWith(MAGIC) || bytes.size() <= MAGIC.size()) return PinStateRead::Damaged;
    if (quint8(bytes[MAGIC.size()]) > VERSION) return PinStateRead::Later;
    const auto body = qUncompress(bytes.mid(MAGIC.size() + 1));
    if (body.isEmpty()) return PinStateRead::Damaged;
    QDataStream fields(body);
    fields.setVersion(STREAM_VERSION);
    QVariantMap values;
    QByteArray records;
    fields >> values >> records;
    const int kind = values.value("kind", -1).toInt();
    if (fields.status() != QDataStream::Ok || kind < 0 || kind > int(PinState::Kind::Animation)) return PinStateRead::Damaged;
    state.kind = PinState::Kind(kind);
    state.placement = placement_from(values.value("placement").toMap());
    state.raised = values.value("raised").toLongLong();
    state.media = values.value("media").toString();
    state.device_pixel_ratio = values.value("dpr", 1.0).toDouble();
    state.text = values.value("text").toString();
    state.html = values.value("html").toString();
    state.formatted = values.value("formatted").toBool();
    state.files = values.value("files").toStringList();
    state.card_size = values.value("card_size").toSize();
    state.animation_path = values.value("animation_path").toString();
    state.image_size = values.value("image_size").toSize();
    state.next_number = values.value("next_number", 1).toInt();
    state.items = records_from_bytes(records).value_or(QList<ItemRecord>());
    return PinStateRead::Ok;
}

QRect rect_on_screens(const QRect &rect, const QList<QRect> &screens) {
    const QSize wanted(std::min(rect.width(), GRAB_SIDE), std::min(rect.height(), GRAB_SIDE));
    const QRect *nearest = nullptr;
    int distance = 0;
    for (const auto &screen : screens) {
        const auto shown = screen.intersected(rect).size();
        if (shown.width() >= wanted.width() && shown.height() >= wanted.height()) return rect;
        const auto apart = rect.center() - QPoint(std::clamp(rect.center().x(), screen.left(), screen.right()), std::clamp(rect.center().y(), screen.top(), screen.bottom()));
        if (nearest && apart.manhattanLength() >= distance) continue;
        nearest = &screen;
        distance = apart.manhattanLength();
    }
    if (!nearest) return rect;
    // One larger than the screen shows its top-left corner.
    return QRect(QPoint(std::max(nearest->left(), std::min(rect.left(), nearest->right() + 1 - rect.width())),
                        std::max(nearest->top(), std::min(rect.top(), nearest->bottom() + 1 - rect.height()))),
                 rect.size());
}
}
