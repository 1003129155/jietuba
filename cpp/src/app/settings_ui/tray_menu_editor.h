#pragma once
#include "ui/reorderable_rows.h"
#include <QJsonArray>
#include <QMap>

class QAbstractButton;
class QLabel;
class QPushButton;

namespace jietuba {
class ComboBox;

// One tray menu item: grip, name and when it shows.
class TrayItemRow : public DraggableRow {
    Q_OBJECT
public:
    explicit TrayItemRow(const QString &key, QWidget *parent = nullptr);
    QString mode() const;
    void set_mode(const QString &mode);
    // Hidden items read muted, so the shown ones stand out.
    void show_mode();
    const QString key;
    QLabel *name = nullptr;
    ComboBox *combo = nullptr;
};

// A line between items; its button removes it.
class TraySeparatorRow : public DraggableRow {
    Q_OBJECT
public:
    explicit TraySeparatorRow(QWidget *parent = nullptr);
    QLabel *name = nullptr;
    QAbstractButton *remove_button = nullptr;
};

// The tray menu as rows dragged into order, edited in place on the settings page. The page scrolls
// instead of the list, so the list is as tall as its rows.
class TrayMenuEditor : public QWidget {
    Q_OBJECT
public:
    explicit TrayMenuEditor(QWidget *parent = nullptr);
    // Shows a layout as tray_layout::normalize reads it.
    void set_entries(const QJsonArray &entries);
    QJsonArray entries() const;
    // A separator at the end, to be dragged into place.
    void add_separator();
    TrayItemRow *item_row(const QString &key) const { return items_.value(key); }
    ReorderableRowList *list = nullptr;
    QPushButton *add_separator_button = nullptr;
signals:
    // A row dropped, a mode picked, a separator added or removed.
    void edited();
    // Rows were added or removed; the group around it sizes itself again.
    void height_changed();
private:
    TraySeparatorRow *new_separator();
    void follow_drop(DraggableRow *row);
    void fit_height();
    QMap<QString, TrayItemRow *> items_;
};
}
