#include "app/settings_ui/components.h"
#include "core/constants.h"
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
#include <algorithm>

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

// Where the files of one feature are saved: the settings are <name>_save_location and <name>_save_path.
struct LocationCard {
    const char *name;
    bool can_ask = true;
    QString attr(const char *part) const { return QString("%1_location_%2").arg(name, part); }
    QString choice_key() const { return QString("%1_save_location").arg(name); }
    QString folder_key() const { return QString("%1_save_path").arg(name); }
};
const LocationCard PIN{"pin", false}, COLLAGE{"collage"}, RECORDING{"recording"}, RECOGNITION{"recognition"}, CLIPBOARD{"clipboard"};
const LocationCard *const LOCATION_CARDS[] = {&PIN, &COLLAGE, &RECORDING, &RECOGNITION, &CLIPBOARD};

QString screenshot_folder(SettingsDialog *dialog) {
    auto *label = dialog->attr<QLabel>("save_path_lbl");
    return label ? label->text() : dialog->config_manager->get_screenshot_save_path();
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

// The folder files go to, or that it is asked for.
void show_save_folder(SettingsDialog *dialog, const LocationCard &kind) {
    auto *card = dialog->attr<SettingCard>(kind.attr("card"));
    if (!card) return;
    const QString choice = dialog->attr<QComboBox>(kind.attr("combo"))->currentData().toString();
    const QString custom = dialog->save_folders[kind.folder_key()];
    card->setContent(choice == "ask" ? dialog->tr_text("You choose where each time.") : choice == "custom" && !custom.isEmpty() ? custom : screenshot_folder(dialog));
    dialog->attr_widget(kind.attr("open"))->setVisible(choice != "ask");
    if (auto *group = qobject_cast<SettingsCardGroup *>(card->parentWidget())) group->refreshHeight();
}

void add_location(SettingsDialog *dialog, SettingsCardGroup *grp, const LocationCard &kind) {
    auto *config = dialog->config_manager;
    auto *card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Save To"), " ", grp);
    card->setControlColumnMax(SettingCard::WIDE_CONTROL_COLUMN_MAX);
    auto *open = open_folder_button(dialog, card);
    card->addControl(open, Qt::AlignRight);
    std::vector<std::pair<QString, QVariant>> choices{{dialog->tr_text("Same as Screenshots"), "screenshot"}, {dialog->tr_text("Custom…"), "custom"}};
    if (kind.can_ask) choices.insert(choices.begin() + 1, {dialog->tr_text("Ask Every Time"), "ask"});
    auto *combo = choice_combo(dialog, card, kind.choice_key(), choices);
    dialog->save_folders[kind.folder_key()] = config->get_app_setting(kind.folder_key()).toString();
    dialog->set_attr(kind.attr("card"), card);
    dialog->set_attr(kind.attr("combo"), combo);
    dialog->set_attr(kind.attr("open"), open);
    combo->setProperty("shown", combo->currentData());
    QObject::connect(combo, &QComboBox::currentIndexChanged, dialog, [dialog, combo, &kind] {
        combo->setProperty("before", combo->property("shown"));
        combo->setProperty("shown", combo->currentData());
        // A person's pick is followed at once by activated, which tells switching to Custom from picking it again.
        combo->setProperty("switched", true);
        QTimer::singleShot(0, combo, [combo] { combo->setProperty("switched", false); });
        show_save_folder(dialog, kind);
    });
    // Custom asks for the folder each time it is picked; cancelling a switch to it goes back to the choice before.
    QObject::connect(combo, &QComboBox::activated, dialog, [dialog, combo, &kind](int index) {
        if (combo->itemData(index).toString() != "custom") return;
        const bool switched = combo->property("switched").toBool();
        const QString current = dialog->save_folders[kind.folder_key()];
        const QPointer<QComboBox> alive(combo);
        const QString folder = get_existing_directory(dialog, dialog->tr_text("Select Save Folder"), current.isEmpty() ? screenshot_folder(dialog) : current);
        // The settings window can go while the folder dialog is open.
        if (!alive) return;
        if (!folder.isEmpty()) {
            dialog->save_folders[kind.folder_key()] = QDir::toNativeSeparators(folder);
            show_save_folder(dialog, kind);
            dialog->schedule_save();
        } else if (switched || current.isEmpty()) {
            const int before = combo->findData(combo->property("before"));
            combo->setCurrentIndex(before >= 0 && before != index ? before : combo->findData(dialog->config_manager->app_defaults().value(kind.choice_key())));
        }
    });
    grp->addSettingCard(card);
    show_save_folder(dialog, kind);
}

// A row under header that shows only while the setting it depends on makes it apply.
void add_dependent_row(SettingsCardGroup *grp, SettingCard *header, SettingCard *row) {
    grp->addSubRow(row);
    mark_search_stand_in(row, header);
    mark_search_stand_in(grp->expander(header)->body(), header);
}

SettingCard *dependent_combo(SettingsDialog *dialog, SettingsCardGroup *grp, SettingCard *header, const char *title, const QString &attr,
                             const std::vector<std::pair<QString, QVariant>> &items, const QString &current) {
    auto *row = new SettingCard(IconSource{}, dialog->tr_text(title), {}, grp);
    auto *combo = new ComboBox(row->controlContainer);
    for (const auto &[label, value] : items) combo->addItem(label, value);
    combo->setCurrentIndex(std::max(0, combo->findData(current)));
    dialog->set_attr(attr, combo);
    row->addControl(combo);
    add_dependent_row(grp, header, row);
    return row;
}

// The image format, with the options of the chosen one under it.
void add_format(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *config = dialog->config_manager;
    auto *card = new SettingCard(FluentIcon::Palette, dialog->tr_text("Image Format"), dialog->tr_text("For images saved without the save window."), grp);
    auto *combo = new ComboBox(card->controlContainer);
    for (const char *name : {"PNG", "JPG", "BMP", "WebP", "PDF"}) combo->addItem(name, QString(name).toUpper());
    combo->setCurrentIndex(std::max(0, combo->findData(config->get_screenshot_format().toUpper())));
    dialog->set_attr("screenshot_format_combo", combo);
    card->addControl(combo);
    grp->addSettingCard(card);

    auto *png = dependent_combo(dialog, grp, card, "PNG Compression", "png_compression_combo", png_compression_choices(), config->get_png_compression());
    auto *pdf = dependent_combo(dialog, grp, card, "PDF Page Size", "pdf_page_size_combo", pdf_page_size_choices(), config->get_pdf_page_size());
    auto *quality = new SettingCard(IconSource{}, dialog->tr_text("Image Quality"), {}, grp);
    auto *slider = new ValueSlider(quality->controlContainer);
    slider->setRange(1, 100);
    slider->setValue(std::clamp(config->get_screenshot_quality(), 1, 100));
    dialog->set_attr("screenshot_quality_slider", slider);
    quality->addControl(slider);
    add_dependent_row(grp, card, quality);

    const auto show_options = [grp, combo, quality, png, pdf] {
        const QString format = combo->currentData().toString();
        const std::pair<QWidget *, bool> rows[] = {{png, format == "PNG"}, {pdf, format == "PDF"}, {quality, format == "JPG" || format == "WEBP"}};
        // Those that apply first: with none shown for a moment the rows would fold away and out again.
        for (const bool shown : {true, false})
            for (const auto &[row, applies] : rows)
                if (applies == shown) grp->setCardVisible(row, shown);
    };
    QObject::connect(combo, &QComboBox::currentIndexChanged, grp, show_options);
    QObject::connect(combo, &QComboBox::currentIndexChanged, dialog, [dialog] { describe_file_names(dialog); });
    show_options();
}

void build_screenshot_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto *config = dialog->config_manager;
    // The path is the card's description, the buttons go in the control column.
    auto *path_card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Save To"), config->get_screenshot_save_path(), grp);
    dialog->set_attr("save_path_lbl", path_card->contentLabel);
    auto *btn_change = new PushButton(dialog->tr_text("Change"), path_card->controlContainer);
    QObject::connect(btn_change, &QPushButton::clicked, dialog, &SettingsDialog::change_save_dir);
    path_card->addControl(btn_change);
    path_card->addControl(open_folder_button(dialog, path_card));
    grp->addSettingCard(path_card);
    add_file_name(dialog, grp, "Screenshot File Name", file_names::Screenshot);
    add_file_name(dialog, grp, "Long Screenshot File Name", file_names::LongScreenshot);
    add_format(dialog, grp);
    // One switch per moment; deliver_screenshot decides.
    add_attr_switch_card(dialog, grp, FluentIcon::Camera, "Auto-save Finished Screenshots",
                         "Confirmed screenshots, long screenshots, global mouse shortcut screenshots and more.",
                         config->get_screenshot_save_enabled(), "save_toggle");
    auto *original = add_attr_switch_card(dialog, grp, FluentIcon::History, "Also Save the Original",
                                          "Saves another copy without the annotations or watermark when there are any.",
                                          config->get_screenshot_save_original_enabled(), "screenshot_save_original_toggle");
    auto *suffix = file_name_card(dialog, grp, "Original Suffix", file_names::OriginalSuffix);
    add_dependent_row(grp, original, suffix);
    const auto show_suffix = [grp, original, suffix] { grp->setCardVisible(suffix, original->isChecked()); };
    QObject::connect(original, &SwitchSettingCard::checkedChanged, suffix, show_suffix);
    show_suffix();
    // Writes the file path to the clipboard (CF_HDROP). Only an auto-saved capture has a path,
    // decided in deliver_screenshot; the switches are stored independently, with no UI coupling.
    // Only the Windows clipboard write carries the path.
    if (!ON_MAC)
        add_attr_switch_card(dialog, grp, FluentIcon::CommandPrompt, "Write File Path to Clipboard",
                             "Lets tools that only recognize a file path (e.g. some terminal apps) paste the screenshot too. Only takes effect when the screenshot is auto-saved.",
                             config->get_clipboard_file_reference_enabled(), "clipboard_file_reference_toggle");
    // The window behind Save in the capture toolbar, the pin menu and the clipboard.
    add_combo_card(dialog, grp, FluentIcon::Save, "Save Dialog", "Used when saving a screenshot, a pin or a clipboard image.", "save_dialog_style_combo",
                   {{dialog->tr_text("Modern (with preview)"), QString("modern")}, {dialog->tr_text(ON_MAC ? "Classic (macOS dialog)" : "Classic (system dialog)"), QString("classic")}},
                   config->get_save_dialog_style());
    // As wide as the file names, so that the controls of the group share their edges; a switch leaves the room to its title.
    for (auto *card : grp->findChildren<SettingCard *>())
        if (!qobject_cast<SwitchSettingCard *>(card)) card->setControlColumnMax(SettingCard::WIDE_CONTROL_COLUMN_MAX);
}

void build_pin_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    add_location(dialog, grp, PIN);
    add_file_name(dialog, grp, "File Name", file_names::Pin);
    add_attr_switch_card(dialog, grp, FluentIcon::Pin, "Auto-save New Pins",
                         "Regular pins, global mouse shortcut pins, long screenshot pins and more.",
                         dialog->config_manager->get_screenshot_pin_save_enabled(), "screenshot_pin_save_toggle");
}

void build_collage_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    add_location(dialog, grp, COLLAGE);
    add_file_name(dialog, grp, "File Name", file_names::Collage);
}

void build_recording_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    add_location(dialog, grp, RECORDING);
    add_file_name(dialog, grp, "GIF File Name", file_names::Gif);
    add_file_name(dialog, grp, "MP4 File Name", file_names::Video);
}

void build_recognition_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    add_location(dialog, grp, RECOGNITION);
    add_file_name(dialog, grp, "File Name", file_names::Recognition);
}

void build_clipboard_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    add_location(dialog, grp, CLIPBOARD);
    add_file_name(dialog, grp, "File Name", file_names::ClipboardExport);
}
}

void show_save_choices(SettingsDialog *dialog) {
    for (const auto *kind : LOCATION_CARDS) show_save_folder(dialog, *kind);
    if (!dialog->save_filename_patterns) return;
    for (int kind = 0; kind < dialog->save_filename_patterns->size(); ++kind)
        if (auto *card = dialog->attr<FileNameCard>(name_attr(file_names::Kind(kind)))) card->setRule(dialog->save_filename_patterns->at(kind));
    describe_file_names(dialog);
}

// One group per feature: where its files go, what they are called and how they are written.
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
    add_group("Screenshot", build_screenshot_section);
    co_await next_piece;
    add_group("Pin", build_pin_section);
    add_group("Collage", build_collage_section);
    co_await next_piece;
    add_group("Screen Recording", build_recording_section);
    co_await next_piece;
    add_group("Recognition Results", build_recognition_section);
    add_group("Clipboard", build_clipboard_section);
    describe_file_names(dialog);
    co_await next_piece;
    add_upload_group(dialog, view, layout);
    co_await next_piece;
    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}
}
