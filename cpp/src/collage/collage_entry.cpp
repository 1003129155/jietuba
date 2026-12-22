#include "collage/collage_entry.h"
#include "collage/collage_import.h"
#include "collage/collage_window.h"
#include "core/i18n.h"

namespace jietuba::collage_entry {
QString image_name(Source source, const QDateTime &when) {
    switch (source) {
    case Source::Screenshot: return collage::timed_name(i18n_tr("Screenshot", "CollageEntry"), when);
    case Source::Pin: return collage::timed_name(i18n_tr("Pin", "CollageEntry"), when);
    case Source::Clipboard: return collage::timed_name(i18n_tr("Clipboard", "CollageEntry"), when);
    }
    return {};
}

void open_window() { CollageWindow::open_with({}); }

void add_clipboard_items(const QList<qint64> &ids) {
    if (!ids.isEmpty()) CollageWindow::open_with({})->add_history_images(ids);
}

void clipboard_image_recorded() {
    if (auto *window = CollageWindow::existing(); window && window->isVisible()) window->refresh_history();
}

void add_images(const QList<QImage> &images, Source source) {
    QList<collage::NewImage> list;
    const QDateTime now = QDateTime::currentDateTime();
    for (const QImage &image : images)
        if (!image.isNull()) list.append({image_name(source, now), image});
    CollageWindow::open_with(list);
}
}
