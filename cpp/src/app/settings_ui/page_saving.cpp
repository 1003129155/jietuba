#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/file_name_card.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/search.h"
#include "core/file_names.h"
#include "core/i18n.h"
#include "core/ui_scale.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "ui/save_image_dialog.h"
#include <QDesktopServices>
#include <QDir>
#include <QTimer>
#include <QUrl>
#include <functional>
#include <initializer_list>
#include <vector>

namespace jietuba {
namespace {
QString name_attr(file_names::Kind kind) { return QString("filename_card_%1").arg(int(kind)); }

QString image_extension(SettingsDialog *dialog) {
    auto *combo = dialog->attr<QComboBox>("screenshot_format_combo");
    return "." + (combo ? combo->currentData().toString() : dialog->config_manager->get_screenshot_format()).toLower();
}

// The name a file saved by this rule now would get.
QString example_name(SettingsDialog *dialog, file_names::Kind kind, const QString &rule) {
    const auto now = QDateTime::currentDateTime();
    switch (kind) {
    case file_names::OriginalSuffix: return file_names::render(dialog->save_filename_patterns->at(file_names::Screenshot), {}, now) + "_" + rule + image_extension(dialog);
    case file_names::LongScreenshot: return file_names::render(rule, "_" + i18n_tr("Vertical", "ScrollCaptureWindow"), now) + image_extension(dialog);
    case file_names::Gif: return file_names::render(rule, {}, now) + ".gif";
    case file_names::Video: return file_names::render(rule, {}, now) + ".mp4";
    case file_names::Recognition: return file_names::render(rule, {}, now) + ".pdf";
    case file_names::ClipboardExport: return file_names::render(rule, {}, now) + ".csv";
    case file_names::Screenshot:
    case file_names::Pin:
    case file_names::Collage: break;
    }
    return file_names::render(rule, {}, now) + image_extension(dialog);
}

void describe_file_names(SettingsDialog *dialog) {
    if (!dialog->save_filename_patterns) return;
    for (int kind = 0; kind < dialog->save_filename_patterns->size(); ++kind) {
        auto *card = dialog->attr<FileNameCard>(name_attr(file_names::Kind(kind)));
        if (!card) continue;
        const QString problem = file_names::problem(card->rule(), card->kind());
        if (problem.isEmpty()) card->setExample(example_name(dialog, card->kind(), card->rule()));
        else card->setProblem(dialog->tr_text(problem.toUtf8().constData()));
    }
}

// Only a rule that can be used is kept, and leaving the field brings back the one kept.
FileNameCard *file_name_card(SettingsDialog *dialog, SettingsCardGroup *grp, const char *title, file_names::Kind kind) {
    auto *card = new FileNameCard(kind, dialog->tr_text(title), grp);
    dialog->set_attr(name_attr(kind), card);
    card->setRule(dialog->save_filename_patterns->at(kind));
    QObject::connect(card->edit, &QLineEdit::textChanged, dialog, [dialog, card] {
        if (file_names::problem(card->rule(), card->kind()).isEmpty()) (*dialog->save_filename_patterns)[card->kind()] = card->rule();
        describe_file_names(dialog);
    });
    QObject::connect(card->edit, &QLineEdit::editingFinished, card, [dialog, card] { card->setRule(dialog->save_filename_patterns->at(card->kind())); });
    return card;
}

void add_file_name(SettingsDialog *dialog, SettingsCardGroup *grp, const char *title, file_names::Kind kind) {
    grp->addSettingCard(file_name_card(dialog, grp, title, kind));
}

// Files whose save opens the save window or goes straight to a folder: <name>_save_location is "ask", "screenshot"
// (auto-save's folder) or "custom", with the custom folder in <name>_save_path.
struct RegularSave {
    const char *name;
    const char *title;
    const char *icon;
    QString attr(const char *part) const { return QString("%1_location_%2").arg(name, part); }
    QString choice_key() const { return QString("%1_save_location").arg(name); }
    QString folder_key() const { return QString("%1_save_path").arg(name); }
};
const RegularSave REGULAR_SAVES[] = {{"collage", "Collage", "collage.svg"},
                                     {"recording", "Screen Recording", "clipboard_file_video.svg"},
                                     {"recognition", "Recognition Results", "文字识别.svg"},
                                     {"clipboard", "Clipboard Export", nullptr}};
const char *const QUICK_SAVE_PATH = "quick_save_path";

QString auto_save_folder(SettingsDialog *dialog) {
    auto *label = dialog->attr<QLabel>("save_path_lbl");
    return label ? label->text() : dialog->config_manager->get_screenshot_save_path();
}

// Auto-save's folder for a kind of file without one of its own.
QString own_folder(SettingsDialog *dialog, const QString &key) {
    const QString own = dialog->save_targets[key];
    return own.isEmpty() ? auto_save_folder(dialog) : own;
}

void show_folder(SettingCard *card, const QString &folder) {
    card->setContent(folder);
    if (auto *group = qobject_cast<SettingsCardGroup *>(card->parentWidget())) group->refreshHeight();
}

PushButton *open_folder_button(SettingsDialog *dialog, SettingCard *card) {
    auto *button = new PushButton(dialog->tr_text("Open"), card->controlContainer);
    QObject::connect(button, &QPushButton::clicked, card, [card] {
        const QString path = card->contentLabel->text();
        QDir().mkpath(path);
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    });
    return button;
}

void show_save_folder(SettingsDialog *dialog, const RegularSave &kind) {
    const bool custom = dialog->attr<QComboBox>(kind.attr("combo"))->currentData().toString() == "custom";
    show_folder(dialog->attr<SettingCard>(kind.attr("card")), custom ? own_folder(dialog, kind.folder_key()) : auto_save_folder(dialog));
}

// Puts the two choices on the stored one.
void show_regular_save(SettingsDialog *dialog, const RegularSave &kind) {
    auto *how = dialog->attr<QComboBox>(kind.attr("how"));
    if (!how) return;
    QString stored = dialog->save_targets[kind.choice_key()];
    if (!QStringList{"ask", "screenshot", "custom"}.contains(stored)) stored = dialog->config_manager->app_defaults().value(kind.choice_key()).toString();
    auto *folder = dialog->attr<QComboBox>(kind.attr("combo"));
    how->setCurrentIndex(how->findData(stored == "ask" ? "ask" : "direct"));
    folder->setCurrentIndex(folder->findData(stored == "custom" ? "custom" : "screenshot"));
    dialog->save_targets[kind.choice_key()] = stored;
    show_save_folder(dialog, kind);
}

// The controls of a group share their edges; a switch leaves the room to its title.
void widen(SettingCard *card, QComboBox *combo = nullptr) {
    card->setControlColumnMax(SettingCard::WIDE_CONTROL_COLUMN_MAX);
    if (combo) combo->setMinimumWidth(dialog_scaled(SettingCard::WIDE_CONTROL_COLUMN_MAX));
}

// A row under header that shows only while the setting it depends on makes it apply.
void add_dependent_row(SettingsCardGroup *grp, SettingCard *header, SettingCard *row) {
    grp->addSubRow(row);
    mark_search_stand_in(row, header);
    mark_search_stand_in(grp->expander(header)->body(), header);
}

void add_regular_save(SettingsDialog *dialog, SettingsCardGroup *grp, const RegularSave &kind) {
    auto *config = dialog->config_manager;
    for (const QString &key : {kind.choice_key(), kind.folder_key()}) dialog->save_targets[key] = config->get_app_setting(key).toString();
    auto *header = new SettingCard(kind.icon ? icon_ref(QString::fromUtf8(kind.icon)) : IconSource(FluentIcon::Paste), dialog->tr_text(kind.title), {}, grp);
    auto *how = new ComboBox(header->controlContainer);
    how->addItem(dialog->tr_text("Open the Save Window"), "ask");
    how->addItem(dialog->tr_text("Save Directly"), "direct");
    widen(header, how);
    header->addControl(how);
    grp->addSettingCard(header);

    auto *row = new SettingCard(IconSource{}, dialog->tr_text("Save To"), " ", grp);
    widen(row);
    auto *open = open_folder_button(dialog, row);
    row->addControl(open, Qt::AlignRight);
    auto *folder = new ComboBox(row->controlContainer);
    folder->addItem(dialog->tr_text("Same as Auto-Save"), "screenshot");
    folder->addItem(dialog->tr_text("Custom…"), "custom");
    row->addControl(folder);
    add_dependent_row(grp, header, row);
    dialog->set_attr(kind.attr("how"), how);
    dialog->set_attr(kind.attr("card"), row);
    dialog->set_attr(kind.attr("combo"), folder);
    dialog->set_attr(kind.attr("open"), open);

    const auto store = [dialog, how, folder, &kind] {
        dialog->save_targets[kind.choice_key()] = how->currentData() == "ask" ? "ask" : folder->currentData().toString();
    };
    const auto show_row = [grp, how, row] { grp->setCardVisible(row, how->currentData() == "direct"); };
    QObject::connect(how, &QComboBox::currentIndexChanged, dialog, [store, show_row] {
        store();
        show_row();
    });
    QObject::connect(folder, &QComboBox::currentIndexChanged, dialog, [dialog, folder, store, &kind] {
        store();
        // A person's pick is followed at once by activated, which tells switching to Custom from picking it again.
        folder->setProperty("switched", true);
        QTimer::singleShot(0, folder, [folder] { folder->setProperty("switched", false); });
        show_save_folder(dialog, kind);
    });
    // Custom asks for the folder each time it is picked; cancelling a switch to it goes back.
    QObject::connect(folder, &QComboBox::activated, dialog, [dialog, folder, &kind](int index) {
        if (folder->itemData(index) != "custom") return;
        const bool switched = folder->property("switched").toBool();
        const bool has_own = !dialog->save_targets[kind.folder_key()].isEmpty();
        const QPointer<QComboBox> alive(folder);
        const QString picked = get_existing_directory(dialog, dialog->tr_text("Select Save Folder"), own_folder(dialog, kind.folder_key()));
        // The settings window can go while the folder dialog is open.
        if (!alive) return;
        if (!picked.isEmpty()) {
            dialog->save_targets[kind.folder_key()] = QDir::toNativeSeparators(picked);
            show_save_folder(dialog, kind);
            dialog->schedule_save();
        } else if (switched || !has_own) {
            folder->setCurrentIndex(folder->findData("screenshot"));
        }
    });
    show_regular_save(dialog, kind);
    show_row();
}

// The settings of one image format choice; a control is found by the setting's name with _combo or _slider.
struct ImageSettings {
    const char *format, *quality, *png, *pdf;
};
const ImageSettings AUTO_SAVE_IMAGE{"screenshot_format", "screenshot_quality", "png_compression", "pdf_page_size"};
const ImageSettings QUICK_SAVE_IMAGE{"quick_save_format", "quick_save_quality", "quick_save_png_compression", "quick_save_pdf_page_size"};

QString combo_attr(const char *key) { return QString(key) + "_combo"; }
QString slider_attr(const char *key) { return QString(key) + "_slider"; }

ComboBox *image_combo(SettingsDialog *dialog, SettingCard *card, const char *key, const std::vector<std::pair<QString, QVariant>> &items) {
    auto *combo = choice_combo(dialog, card, key, items);
    dialog->set_attr(combo_attr(key), combo);
    widen(card, combo);
    return combo;
}

// The image format, with the options of the chosen one under it. With a header all of them are rows under it, shown
// while shows_all returns true. The function returned shows and hides the rows.
std::function<void()> add_format(SettingsDialog *dialog, SettingsCardGroup *grp, const ImageSettings &keys, SettingCard *header = nullptr,
                                 std::function<bool()> shows_all = {}) {
    auto *config = dialog->config_manager;
    auto *card = new SettingCard(header ? IconSource{} : IconSource(FluentIcon::Palette), dialog->tr_text("Image Format"), {}, grp);
    auto *combo = image_combo(dialog, card, keys.format, {{"PNG", "PNG"}, {"JPG", "JPG"}, {"BMP", "BMP"}, {"WebP", "WEBP"}, {"PDF", "PDF"}});
    if (header) add_dependent_row(grp, header, card);
    else grp->addSettingCard(card);

    auto *top = header ? header : card;
    const auto option_row = [&](const char *title) { return new SettingCard(IconSource{}, dialog->tr_text(title), {}, grp); };
    auto *png = option_row("PNG Compression");
    image_combo(dialog, png, keys.png, png_compression_choices());
    auto *pdf = option_row("PDF Page Size");
    image_combo(dialog, pdf, keys.pdf, pdf_page_size_choices());
    auto *quality = option_row("Image Quality");
    widen(quality);
    auto *slider = new ValueSlider(quality->controlContainer);
    slider->setRange(1, 100);
    slider->setValue(config->get_app_setting(keys.quality).toInt());
    dialog->behavior_controls.emplace_back(keys.quality, slider);
    dialog->set_attr(slider_attr(keys.quality), slider);
    quality->addControl(slider);
    for (auto *row : {png, pdf, quality}) add_dependent_row(grp, top, row);

    const auto show_options = [grp, combo, header, card, quality, png, pdf, shows_all] {
        const QString format = combo->currentData().toString();
        const bool all = !shows_all || shows_all();
        std::vector<std::pair<QWidget *, bool>> rows{{png, all && format == "PNG"}, {pdf, all && format == "PDF"}, {quality, all && (format == "JPG" || format == "WEBP")}};
        if (header) rows.emplace_back(card, all);
        // Those that apply first: with none shown for a moment the rows would fold away and out again.
        for (const bool shown : {true, false})
            for (const auto &[row, applies] : rows)
                if (applies == shown) grp->setCardVisible(row, shown);
    };
    QObject::connect(combo, &QComboBox::currentIndexChanged, grp, show_options);
    show_options();
    return show_options;
}

void build_auto_save_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *config = dialog->config_manager;
    // The path is the card's description, the buttons go in the control column.
    auto *path_card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Save To"), config->get_screenshot_save_path(), grp);
    widen(path_card);
    dialog->set_attr("save_path_lbl", path_card->contentLabel);
    auto *btn_change = new PushButton(dialog->tr_text("Change"), path_card->controlContainer);
    QObject::connect(btn_change, &QPushButton::clicked, dialog, &SettingsDialog::change_save_dir);
    path_card->addControl(btn_change);
    path_card->addControl(open_folder_button(dialog, path_card));
    grp->addSettingCard(path_card);
    add_format(dialog, grp, AUTO_SAVE_IMAGE);
    QObject::connect(dialog->attr<QComboBox>(combo_attr(AUTO_SAVE_IMAGE.format)), &QComboBox::currentIndexChanged, dialog, [dialog] { describe_file_names(dialog); });
    // One switch per moment; deliver_screenshot decides.
    add_attr_switch_card(dialog, grp, FluentIcon::Camera, "Auto-save Finished Screenshots",
                         "Confirmed screenshots, long screenshots, global mouse shortcut screenshots and more.",
                         config->get_screenshot_save_enabled(), "save_toggle");
    add_attr_switch_card(dialog, grp, FluentIcon::Pin, "Auto-save New Pins",
                         "Regular pins, global mouse shortcut pins, long screenshot pins and more.",
                         config->get_screenshot_pin_save_enabled(), "screenshot_pin_save_toggle");
    add_attr_switch_card(dialog, grp, FluentIcon::History, "Also Save the Original",
                         "Saves another copy without the annotations or watermark when there are any.",
                         config->get_screenshot_save_original_enabled(), "screenshot_save_original_toggle");
    // Writes the file path to the clipboard (CF_HDROP). Only an auto-saved capture has a path,
    // decided in deliver_screenshot; the switches are stored independently, with no UI coupling.
    add_attr_switch_card(dialog, grp, FluentIcon::CommandPrompt, "Write File Path to Clipboard",
                         "Lets tools that only recognize a file path (e.g. some terminal apps) paste the screenshot too. Only takes effect when the screenshot is auto-saved.",
                         config->get_clipboard_file_reference_enabled(), "clipboard_file_reference_toggle");
}

void build_regular_save_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    for (const auto &kind : REGULAR_SAVES) add_regular_save(dialog, grp, kind);
    auto *style = add_combo_card(dialog, grp, FluentIcon::Save, "Save Window Style", "Used when saving screenshots, pins, collages and clipboard images.",
                                 "save_dialog_style_combo",
                                 {{dialog->tr_text("Modern (with preview)"), QString("modern")}, {dialog->tr_text("Classic (system dialog)"), QString("classic")}},
                                 dialog->config_manager->get_save_dialog_style());
    widen(qobject_cast<SettingCard *>(style->parentWidget()->parentWidget()), style);
}

void show_quick_save_folder(SettingsDialog *dialog) {
    if (auto *row = dialog->attr<SettingCard>("quick_save_path_card")) show_folder(row, own_folder(dialog, QUICK_SAVE_PATH));
}

// The first time Quick Save gets settings of its own they start as auto-save's.
void copy_auto_save_to_quick_save(SettingsDialog *dialog) {
    dialog->save_targets[QUICK_SAVE_PATH] = auto_save_folder(dialog);
    show_quick_save_folder(dialog);
    for (const auto &key : {&ImageSettings::format, &ImageSettings::png, &ImageSettings::pdf})
        dialog->attr<QComboBox>(combo_attr(QUICK_SAVE_IMAGE.*key))->setCurrentIndex(dialog->attr<QComboBox>(combo_attr(AUTO_SAVE_IMAGE.*key))->currentIndex());
    dialog->attr<ValueSlider>(slider_attr(QUICK_SAVE_IMAGE.quality))->setValue(dialog->attr<ValueSlider>(slider_attr(AUTO_SAVE_IMAGE.quality))->value());
    dialog->attr<SwitchSettingCard>("quick_save_original_toggle")->setChecked(dialog->attr<SwitchSettingCard>("screenshot_save_original_toggle")->isChecked());
}

void build_quick_save_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    dialog->save_targets[QUICK_SAVE_PATH] = dialog->config_manager->get_quick_save_path();
    auto *header = new SettingCard(icon_ref(QString::fromUtf8("快速保存.svg")), dialog->tr_text("Save Settings"), {}, grp);
    auto *mode = choice_combo(dialog, header, "quick_save_mode", {{dialog->tr_text("Same as Auto-Save"), "auto"}, {dialog->tr_text("Custom"), "custom"}});
    widen(header, mode);
    dialog->set_attr("quick_save_mode_combo", mode);
    grp->addSettingCard(header);

    auto *path = new SettingCard(IconSource{}, dialog->tr_text("Save To"), " ", grp);
    widen(path);
    dialog->set_attr("quick_save_path_card", path);
    auto *change = new PushButton(dialog->tr_text("Change"), path->controlContainer);
    QObject::connect(change, &QPushButton::clicked, dialog, [dialog, alive = QPointer<SettingCard>(path)] {
        const QString picked = get_existing_directory(dialog, dialog->tr_text("Select Save Folder"), own_folder(dialog, QUICK_SAVE_PATH));
        if (!alive || picked.isEmpty()) return;
        dialog->save_targets[QUICK_SAVE_PATH] = QDir::toNativeSeparators(picked);
        show_quick_save_folder(dialog);
        dialog->schedule_save();
    });
    path->addControl(change);
    path->addControl(open_folder_button(dialog, path));
    add_dependent_row(grp, header, path);

    const auto custom = [mode] { return mode->currentData() == "custom"; };
    const auto show_format = add_format(dialog, grp, QUICK_SAVE_IMAGE, header, custom);
    auto *original = new SwitchSettingCard(IconSource{}, dialog->tr_text("Also Save the Original"), {}, grp);
    original->setChecked(dialog->config_manager->get_quick_save_original_enabled());
    dialog->behavior_controls.emplace_back("quick_save_original_enabled", original);
    dialog->set_attr("quick_save_original_toggle", original);
    add_dependent_row(grp, header, original);

    const auto show_rows = [grp, custom, path, original, show_format] {
        for (auto *row : std::initializer_list<QWidget *>{path, original}) grp->setCardVisible(row, custom());
        show_format();
    };
    QObject::connect(mode, &QComboBox::currentIndexChanged, grp, show_rows);
    QObject::connect(mode, &QComboBox::activated, dialog, [dialog, custom] {
        if (custom() && dialog->save_targets[QUICK_SAVE_PATH].isEmpty()) copy_auto_save_to_quick_save(dialog);
    });
    show_quick_save_folder(dialog);
    show_rows();
}

void build_file_names_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    const std::pair<const char *, file_names::Kind> rows[] = {
        {"Screenshot", file_names::Screenshot}, {"Long Screenshot", file_names::LongScreenshot}, {"Pin", file_names::Pin},
        {"Collage", file_names::Collage}, {"GIF", file_names::Gif}, {"MP4", file_names::Video},
        {"Recognition Results", file_names::Recognition}, {"Clipboard Export", file_names::ClipboardExport}, {"Original Suffix", file_names::OriginalSuffix}};
    for (const auto &[title, kind] : rows) add_file_name(dialog, grp, title, kind);
}
}

void show_save_choices(SettingsDialog *dialog) {
    for (const auto &kind : REGULAR_SAVES) show_regular_save(dialog, kind);
    show_quick_save_folder(dialog);
    if (!dialog->save_filename_patterns) return;
    for (int kind = 0; kind < dialog->save_filename_patterns->size(); ++kind)
        if (auto *card = dialog->attr<FileNameCard>(name_attr(file_names::Kind(kind)))) card->setRule(dialog->save_filename_patterns->at(kind));
    describe_file_names(dialog);
}

// One group per way of saving, then the names of every kind of file.
PageBuild create_saving_page(SettingsDialog *dialog) {
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));
    dialog->save_filename_patterns = file_names::load(*dialog->config_manager);
    const auto add_group = [dialog, view = view, layout](const char *title, void (*build)(SettingsDialog *, SettingsCardGroup *)) {
        auto *group = new SettingsCardGroup(dialog->tr_text(title), view);
        build(dialog, group);
        layout->addWidget(group);
    };
    add_group("Auto-Save", build_auto_save_section);
    co_await next_piece;
    add_group("Regular Save", build_regular_save_section);
    co_await next_piece;
    add_group("Quick Save", build_quick_save_section);
    co_await next_piece;
    add_group("Default File Names", build_file_names_section);
    describe_file_names(dialog);
    co_await next_piece;
    add_upload_group(dialog, view, layout);
    co_await next_piece;
    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}
}
