#include "app/settings_ui/tray_menu_editor.h"
#include "core/qt_utils.h"
#include "core/resource_manager.h"
#include "core/ui_theme.h"
#include "core/ui_scale.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/fluent_lite/theme.h"
#include "app/settings_ui/dialog.h"
#include "ui/tray_layout.h"
#include <QHBoxLayout>
#include <QPainter>
#include <QVBoxLayout>

namespace jietuba {
namespace {
// The rule a separator row draws across its free width, as the menu draws its separators.
class RuleLine : public QWidget {
public:
    explicit RuleLine(QWidget *parent) : QWidget(parent) { setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred); }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.fillRect(QRect(0, height() / 2, width(), std::max(1, dialog_scaled(1))), css_color(ui_tokens(this).divider));
    }
};

QHBoxLayout *row_layout(DraggableRow *row) {
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(dialog_scaled(10), dialog_scaled(6), dialog_scaled(12), dialog_scaled(6));
    layout->setSpacing(dialog_scaled(10));
    layout->addWidget(row->grip);
    return layout;
}
}

TrayItemRow::TrayItemRow(const QString &key, QWidget *parent) : DraggableRow(parent), key(key) {
    auto *layout = row_layout(this);
    name = new BodyLabel(tray_layout::item_text(key), this);
    configure_dialog_control(*name);
    layout->addWidget(name, 1);
    combo = new ComboBox(this);
    combo->addItem(settings_tr("Show"), tray_layout::SHOW);
    if (tray_layout::is_switch(key)) combo->addItem(settings_tr("Show Only When On"), tray_layout::WHEN_ON);
    if (tray_layout::can_hide(key)) combo->addItem(settings_tr("Hide"), tray_layout::HIDE);
    configure_dialog_control(*combo);
    layout->addWidget(combo);
    show_mode();
    connect(combo, &QComboBox::currentIndexChanged, this, &TrayItemRow::show_mode);
    connect(get_ui_theme(), &UIThemeManager::theme_changed, this, &TrayItemRow::show_mode);
}

QString TrayItemRow::mode() const { return combo->currentData().toString(); }

void TrayItemRow::set_mode(const QString &mode) { combo->setCurrentIndex(std::max(0, combo->findData(mode))); }

void TrayItemRow::show_mode() {
    const auto &tokens = ui_tokens(name);
    set_own_style(name, QString("background: transparent; color: %1; font: %2px %3;")
                            .arg(mode() == tray_layout::HIDE ? tokens.fg_muted : tokens.fg)
                            .arg(widget_scaled(name, 14))
                            .arg(FONT_FAMILY));
}

TraySeparatorRow::TraySeparatorRow(QWidget *parent) : DraggableRow(parent) {
    auto *layout = row_layout(this);
    name = new CaptionLabel(settings_tr("Divider"), this);
    // One line beside the rule, which would otherwise squeeze it.
    name->setWordWrap(false);
    name->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    configure_dialog_control(*name);
    layout->addWidget(name);
    layout->addWidget(new RuleLine(this), 1);
    auto *button = new TransparentToolButton(FluentIcon::Delete, this);
    button->setToolTip(settings_tr("Delete"));
    configure_dialog_control(*button);
    remove_button = button;
    layout->addWidget(button);
}

TrayMenuEditor::TrayMenuEditor(QWidget *parent) : QWidget(parent) {
    list = new ReorderableRowList(this);
    list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (const auto &key : tray_layout::item_keys()) {
        auto *row = new TrayItemRow(key);
        items_.insert(key, row);
        connect(row->combo, &QComboBox::currentIndexChanged, this, &TrayMenuEditor::edited);
    }
    // One width for every combo, so the column lines up whether or not a row offers "only when on".
    int combo_width = 0;
    for (auto *row : items_) {
        row->combo->ensurePolished();
        combo_width = std::max(combo_width, row->combo->sizeHint().width());
    }
    for (auto *row : items_) row->combo->setFixedWidth(combo_width);
    auto *add_button = new PushButton(settings_tr("Add Divider"), this);
    add_button->setIcon(IconSource(ResourceManager::get_icon_path("add.svg")));
    configure_dialog_control(*add_button);
    add_separator_button = add_button;
    connect(add_separator_button, &QPushButton::clicked, this, &TrayMenuEditor::add_separator);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(dialog_scaled(8));
    layout->addWidget(list);
    layout->addWidget(add_separator_button, 0, Qt::AlignLeft);
    set_entries(tray_layout::default_layout());
}

TraySeparatorRow *TrayMenuEditor::new_separator() {
    auto *row = new TraySeparatorRow;
    // As tall as an item row, so rows keep one rhythm.
    row->setFixedHeight(items_.first()->sizeHint().height());
    connect(row->remove_button, &QAbstractButton::clicked, this, [this, row] {
        list->remove_row(row);
        fit_height();
        emit edited();
    });
    return row;
}

void TrayMenuEditor::follow_drop(DraggableRow *row) {
    if (row->property("trayDropFollowed").toBool()) return;
    row->setProperty("trayDropFollowed", true);
    connect(row->grip, &DragGrip::released, this, &TrayMenuEditor::edited);
}

void TrayMenuEditor::set_entries(const QJsonArray &entries) {
    // Filling in is not an edit.
    QSignalBlocker blocker(this);
    // Separator rows are reused in order; the rest go and new ones are made.
    QList<DraggableRow *> separators;
    for (auto *row : list->rows())
        if (qobject_cast<TraySeparatorRow *>(row)) separators.append(row);
    QList<DraggableRow *> order;
    for (const auto &value : tray_layout::normalize(entries)) {
        const auto entry = value.toArray();
        const auto key = entry[0].toString();
        if (key == tray_layout::SEPARATOR) {
            order.append(separators.isEmpty() ? new_separator() : separators.takeFirst());
            continue;
        }
        auto *row = items_.value(key);
        row->set_mode(entry[1].toString());
        order.append(row);
    }
    list->set_rows(order);
    for (auto *row : order) follow_drop(row);
    blocker.unblock();
    fit_height();
}

QJsonArray TrayMenuEditor::entries() const {
    QJsonArray result;
    for (auto *row : list->rows()) {
        if (auto *item = qobject_cast<TrayItemRow *>(row)) result.append(QJsonArray{item->key, item->mode()});
        else result.append(QJsonArray{tray_layout::SEPARATOR});
    }
    return result;
}

void TrayMenuEditor::add_separator() {
    auto *row = new_separator();
    list->add_row(row);
    follow_drop(row);
    fit_height();
    // Rows added after the page was built miss the page's scaling and wheel guard.
    configure_dialog_controls(*row);
    emit edited();
}

void TrayMenuEditor::fit_height() {
    list->setFixedHeight(list->content_height());
    updateGeometry();
    emit height_changed();
}
}
