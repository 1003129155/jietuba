#pragma once
#include "canvas/items/item_record.h"
#include <QByteArray>
#include <QList>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <optional>

namespace jietuba {
// A pin shrunk to a thumbnail: where it stands and the part of the image it shows.
struct PinThumbnail {
    QRect shown;
    QPointF center;
    std::optional<QRectF> region;
    bool operator==(const PinThumbnail &) const = default;
};

// How a pin stands on the screen: what it takes to open the same pin in the same place.
struct PinPlacement {
    // The top-left corner; of the pin it goes back to while it is a thumbnail.
    QPoint position;
    double scale = 1.0;
    int rotation = 0;
    bool flip_h = false, flip_v = false;
    // Without click-through, whose own opacity is set while it is on.
    double opacity = 1.0;
    std::optional<double> click_through_opacity;
    bool on_top = true;
    bool locked = false;
    bool border = true;
    bool annotations_hidden = false;
    std::optional<PinThumbnail> thumbnail;
    bool operator==(const PinPlacement &) const = default;
};

// An open pin as plain values, for a file. Safe to pass between threads.
struct PinState {
    enum class Kind { Image, Text, Files, Animation };
    Kind kind = Kind::Image;
    PinPlacement placement;
    // When it last came to the front, in ms: later ones stand above earlier ones.
    qint64 raised = 0;
    // The file beside this one with the picture or the animation; empty for text and files.
    QString media;
    double device_pixel_ratio = 1.0;
    // A text pin.
    QString text, html;
    bool formatted = false;
    // A pin of files, and the size its cards are laid out in.
    QStringList files;
    QSize card_size;
    // Where an animation was copied from.
    QString animation_path;
    QList<ItemRecord> items;
    QSize image_size;
    int next_number = 1;

    QByteArray to_bytes() const;
};

// What reading a state file gives: a file of a later version is not this program's to judge.
enum class PinStateRead { Ok, Damaged, Later };
PinStateRead read_pin_state(const QByteArray &bytes, PinState &state);

// Moves rect into the nearest of screens when too little of it shows on any of them to grab it.
QRect rect_on_screens(const QRect &rect, const QList<QRect> &screens);
}
