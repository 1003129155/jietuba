#include "core/ui_scale.h"
#include "core/file_names.h"
#include "core/theme.h"
#include "app/settings_ui/file_name_dialog.h"
#include "core/ui_theme.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "settings/color_formats.h"
#include "settings/tool_settings.h"
#include "ui/dialogs.h"
#include "ui/fluent_lite/buttons.h"
#include "ui/fluent_lite/inputs.h"
#include "ui/fluent_lite/labels.h"
#include "app/settings_ui/color_format_dialog.h"
#include "app/settings_ui/components.h"
#include "app/settings_ui/dialog.h"
#include "app/settings_ui/excluded_programs_dialog.h"
#include "app/settings_ui/pages.h"
#include "app/settings_ui/ppocr_model_dialog.h"
#include <QHash>
#include <QDir>
#include <QJsonArray>
#include <QStandardItemModel>
#include <QTimer>
#include <algorithm>
#include <tuple>

namespace jietuba {
namespace {
// Opens the colour format manager; the result is kept on the dialog and saved when it closes.
void manage_color_formats(SettingsDialog *dialog) {
    GuardedDialog<ColorFormatDialog> editor(*dialog->magnifier_color_formats, dialog);
    if (exec_dialog(editor.get())) dialog->magnifier_color_formats = editor->entries();
}

// The OCR combo's item for a PP-OCR model is this prefix and the model id.
const QString PPOCR_PREFIX = "ppocr_rust:";
// The last item, which opens the model manager.
const QString MANAGE_MODELS = "manage_models";

// Deleting the model in use sets the engine to Auto at once, so no setting is left pointing at a
// deleted model; a model only picked in the combo puts the combo back on Auto.
void on_model_removed(SettingsDialog *dialog, PpocrModelDialog *window, const QString &model_id) {
    auto *config = dialog->config_manager;
    auto *combo = dialog->attr<QComboBox>("ocr_engine_combo");
    const bool in_use = config->get_ocr_engine() == OCRManager::ENGINE_PP_RUST && config->get_ppocr_model() == model_id;
    if (in_use) {
        config->set_ocr_engine(OCRManager::ENGINE_AUTO);
        set_ocr_engine(OCRManager::ENGINE_AUTO);
        dialog->update_snapshot("ocr_engine_combo", OCRManager::ENGINE_AUTO);
    }
    if (in_use || combo->property("selected").toString() == PPOCR_PREFIX + model_id) {
        combo->setProperty("selected", OCRManager::ENGINE_AUTO);
        window->show_status(dialog->tr_text("The deleted model was selected for OCR, so OCR now uses Auto."));
    }
}

// Mask colour, selection border and handles.
void build_appearance_section(SettingsDialog *dialog, SettingsCardGroup *grp) {
    auto &theme = get_theme();
    const QColor mask = theme.mask_color();
    add_color_card(dialog, grp, FluentIcon::Brush, "Mask Color", "Select Mask Color", dialog->appearance_mask_color, "_mask_color_btn",
                   QColor(mask.red(), mask.green(), mask.blue()));

    // Border width steps come from the theme manager rather than a list of their own here.
    std::vector<std::pair<QString, QVariant>> widths;
    for (int width : ThemeManager::BORDER_WIDTH_OPTIONS) widths.emplace_back(QString("%1px").arg(width), width);
    add_combo_card(dialog, grp, FluentIcon::Edit, "Selection Border Width", "Thickness of the selection outline.", "_selection_border_combo", widths,
                   theme.selection_border_width());
    // Hidden handles are only not drawn; all eight directions still drag.
    add_combo_card(dialog, grp, FluentIcon::Alignment, "Selection Handles", "Hidden handles can still be dragged to resize.", "_selection_handle_combo",
                   {{dialog->tr_text("8 handles"), ThemeManager::HANDLES_ALL},
                    {dialog->tr_text("4 corners"), ThemeManager::HANDLES_CORNERS},
                    {dialog->tr_text("None"), ThemeManager::HANDLES_NONE}},
                   theme.selection_handle_style());
    // Diameter and ring width read as one, so only small / medium / large rather than two pixel settings.
    add_combo_card(dialog, grp, FluentIcon::Edit, "Selection Handle Size", "Size of the selection handles.", "_selection_handle_size_combo",
                   {{dialog->tr_text("Small"), ThemeManager::HANDLE_SIZE_SMALL},
                    {dialog->tr_text("Medium size"), ThemeManager::HANDLE_SIZE_MEDIUM},
                    {dialog->tr_text("Large"), ThemeManager::HANDLE_SIZE_LARGE}},
                   theme.selection_handle_size());
}

// Opens the model manager; file changes take effect at once, and the OCR list is refilled
// afterwards with the item that was selected before.
void open_model_manager(SettingsDialog *dialog) {
    if (auto *open = dialog->attr<PpocrModelDialog>("_ppocr_model_dialog")) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto *combo = dialog->attr<QComboBox>("ocr_engine_combo");
    GuardedDialog<PpocrModelDialog> guarded(dialog);
    auto *window = guarded.get();
    dialog->set_attr("_ppocr_model_dialog", window);
    QObject::connect(window, &PpocrModelDialog::model_removed, dialog, [dialog, window](const QString &model_id) { on_model_removed(dialog, window, model_id); });
    QObject::connect(window, &PpocrModelDialog::models_changed, dialog, dialog->ocr_refresh);
    exec_dialog(window);
    if (!guarded) return;
    const auto [engine, model_id] = ocr_choice(combo->property("selected").toString());
    fill_ocr_engines(dialog, engine, model_id.value_or(dialog->config_manager->get_ppocr_model()));
    dialog->ocr_refresh();
}

// Picking "Download more models..." opens the manager; any other item becomes the selection.
void on_ocr_engine_activated(SettingsDialog *dialog) {
    auto *combo = dialog->attr<QComboBox>("ocr_engine_combo");
    const QString data = combo->currentData().toString();
    if (data == MANAGE_MODELS) open_model_manager(dialog);
    else combo->setProperty("selected", data);
}

SwitchSettingCard *switch_card(SettingsDialog *dialog, SettingsCardGroup *group, FluentIcon icon, const char *title, const char *content, bool checked,
                               const QString &attr, void (ToolSettingsManager::*changed)(bool) = nullptr) {
    auto *card = new SwitchSettingCard(icon, dialog->tr_text(title), dialog->tr_text(content), group);
    card->setChecked(checked);
    dialog->set_attr(attr, card);
    group->addSettingCard(card);
    // A change made elsewhere moves this card and its saved state only: a pending save neither undoes it nor drops other edits.
    if (changed) QObject::connect(dialog->config_manager, changed, card, [dialog, card, attr](bool on) {
        const QSignalBlocker blocker(card);
        card->setChecked(on);
        dialog->update_snapshot(attr, on);
    });
    return card;
}

void apply_ocr_install_state(SettingsDialog *dialog) {
    if (dialog->ocr_install_state.isEmpty()) return;
    const auto &state = dialog->ocr_install_state;
    const bool available = state.value("has_oneocr").toBool() ||
                           (state.value("runtime_ready").toBool() && !state.value("installed_models").toJsonArray().isEmpty());
    if (auto *card = dialog->attr<SettingCard>("ocr_unavailable_card")) {
        auto *group = dialog->attr<SettingsCardGroup>("ocr_settings_group");
        group->setCardVisible(card, !available);
        group->refreshHeight();
    }
    if (auto *combo = dialog->attr<QComboBox>("ocr_engine_combo")) {
        for (auto it = state.begin(); it != state.end(); ++it) combo->setProperty(it.key().toUtf8().constData(), it.value());
        const auto [engine, model_id] = ocr_choice(ocr_selection(combo));
        fill_ocr_engines(dialog, engine, model_id.value_or(dialog->config_manager->get_ppocr_model()));
        combo->setProperty("queried", true);
    }
    if (auto *toggle = dialog->attr_widget("ocr_enable_toggle")) toggle->setEnabled(available);
}
}

void show_recording_folder(SettingsDialog *dialog) {
    auto *card = dialog->attr<SettingCard>("recording_location_card");
    auto *combo = dialog->attr<QComboBox>("recording_location_combo");
    if (!card || !combo || !dialog->recording_save_folder) return;
    card->setContent(combo->currentData().toString() == "custom" ? *dialog->recording_save_folder : QString());
    if (auto *group = dialog->attr<SettingsCardGroup>("recording_group")) group->refreshHeight();
}

void open_ocr_model_manager(SettingsDialog *dialog) {
    if (dialog->has_attr("ocr_engine_combo")) open_model_manager(dialog);
}

void ensure_ocr_refresh(SettingsDialog *dialog) {
    apply_ocr_install_state(dialog);
    if (dialog->ocr_refresh) {
        dialog->ocr_refresh();
        return;
    }
    const QString root = ppocr_models::models_root();
    const QString fallback = ppocr_models::fallback_runtime_path();
    dialog->ocr_refresh = dialog->add_external_refresh([root, fallback] {
        const bool runtime = ppocr_runtime_supported(QDir(root).filePath("onnxruntime.dll")) || ppocr_runtime_supported(fallback);
        return QVariantMap{{"has_oneocr", snipping_tool_ocr_installed()}, {"runtime_ready", runtime},
                           {"installed_models", ppocr_models::installed(root)}, {"catalog_models", ppocr_models::catalog().value("models").toArray()}};
    }, [dialog](const QVariantMap &state) {
        dialog->ocr_install_state = state;
        apply_ocr_install_state(dialog);
    });
    QObject::connect(model_downloads(), &ModelDownloads::models_changed, dialog, dialog->ocr_refresh);
}

PageBuild create_capture_page(SettingsDialog *dialog) {
    auto *config = dialog->config_manager;
    auto [scroll, view] = page_scroll_area(dialog);
    auto *layout = new QVBoxLayout(view);
    layout->setContentsMargins(0, 0, dialog_scaled(10), page_bottom_margin());
    layout->setSpacing(dialog_scaled(14));

    // ── Capture ──
    auto *grp_engine = new SettingsCardGroup(dialog->tr_text("General"), view, "capture");
    auto *engine_card = new SettingCard(FluentIcon::Camera, dialog->tr_text("Capture Engine"),
                                        dialog->tr_text("Auto uses the HDR engine when a display has HDR turned on."), grp_engine);
    auto *capture_engine_combo = new ComboBox(engine_card->controlContainer);
    // HDR is the engine's name and is not translated.
    for (const auto &[label, engine] : {std::make_pair(dialog->tr_text("Auto (Recommended)"), "auto"), std::make_pair(dialog->tr_text("Standard"), "mss"),
                                        std::make_pair(QString("HDR"), "hdr")})
        capture_engine_combo->addItem(label, QString(engine));
    capture_engine_combo->setCurrentIndex(CAPTURE_ENGINE_CHOICES.indexOf(config->get_capture_engine()));
    dialog->set_attr("capture_engine_combo", capture_engine_combo);
    engine_card->addControl(capture_engine_combo);
    grp_engine->addSettingCard(engine_card);
    const auto behavior_switch = [&](FluentIcon icon, const char *title, const char *content, bool checked, const QString &key) {
        auto *card = new SwitchSettingCard(icon, dialog->tr_text(title), dialog->tr_text(content), grp_engine);
        card->setChecked(checked);
        dialog->behavior_controls.emplace_back(key, card);
        grp_engine->addSettingCard(card);
    };
    behavior_switch(FluentIcon::Camera, "Include Mouse Pointer", "Draw the mouse pointer into the screenshot where it was when capturing started.",
                    config->get_capture_include_cursor(), "capture_include_cursor");
    behavior_switch(FluentIcon::Layout, "Fullscreen Crosshair", "Show horizontal and vertical guide lines across the screen while capturing.",
                    config->get_capture_fullscreen_crosshair(), "capture_fullscreen_crosshair");
    layout->addWidget(grp_engine);
    co_await next_piece;

    // ── Image saving ──
    auto *grp_save = new SettingsCardGroup(dialog->tr_text("Image Saving"), view, "capture");
    // Auto-save has one switch per moment under this title card; deliver_screenshot decides.
    grp_save->addSettingCard(new SettingCard(FluentIcon::Save, dialog->tr_text("Auto-save"),
                                             dialog->tr_text("Screenshots are saved to the save folder automatically when the actions below finish."), grp_save));
    auto *save_card = new SubSwitchSettingCard(dialog->tr_text("When a Screenshot Is Done"),
                                               dialog->tr_text("Saves when a screenshot is finished, including confirming a screenshot, long screenshots, "
                                                               "global mouse shortcut screenshots, and more."),
                                               grp_save);
    save_card->setChecked(config->get_screenshot_save_enabled());
    dialog->set_attr("save_toggle", save_card);
    grp_save->addSettingCard(save_card);
    auto *pin_save_card = new SubSwitchSettingCard(dialog->tr_text("When a Pinned Image Is Created"),
                                                   dialog->tr_text("Saves when a selected region becomes a pinned image, including regular pins, "
                                                                   "global mouse shortcut pins, long screenshot pins, and more."),
                                                   grp_save);
    pin_save_card->setChecked(config->get_screenshot_pin_save_enabled());
    dialog->set_attr("screenshot_pin_save_toggle", pin_save_card);
    grp_save->addSettingCard(pin_save_card);
    // The save folder: the path is the card description, the buttons go in the control column.
    auto *path_card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Save Folder"), config->get_screenshot_save_path(), grp_save);
    dialog->set_attr("save_path_lbl", path_card->contentLabel);
    auto *btn_change = new PushButton(dialog->tr_text("Change"), path_card->controlContainer);
    QObject::connect(btn_change, &QPushButton::clicked, dialog, &SettingsDialog::change_save_dir);
    auto *btn_open = new PushButton(dialog->tr_text("Open"), path_card->controlContainer);
    QObject::connect(btn_open, &QPushButton::clicked, dialog, &SettingsDialog::open_save_dir);
    path_card->addControl(btn_change);
    path_card->addControl(btn_open);
    grp_save->addSettingCard(path_card);
    // Save format.
    auto *fmt_card = new SettingCard(FluentIcon::Document, dialog->tr_text("Save Format"), dialog->tr_text("File format for auto-saved screenshots."), grp_save);
    auto *format_combo = new ComboBox(fmt_card->controlContainer);
    for (const auto &[label, value] : {std::make_pair("PNG", "PNG"), std::make_pair("JPG", "JPG"), std::make_pair("BMP", "BMP"), std::make_pair("WebP", "WEBP"), std::make_pair("PDF", "PDF")})
        format_combo->addItem(label, QString(value));
    format_combo->setCurrentIndex(std::max<int>(0, QStringList{"PNG", "JPG", "BMP", "WEBP", "PDF"}.indexOf(config->get_screenshot_format().toUpper())));
    dialog->set_attr("screenshot_format_combo", format_combo);
    fmt_card->addControl(format_combo);
    grp_save->addSettingCard(fmt_card);
    // The save dialog keeps a quality of its own, so this is the quality of every other way of saving.
    auto *quality_card = new SettingCard(FluentIcon::Filter, dialog->tr_text("Image Quality"),
                                         dialog->tr_text("Only affects JPG and WebP, in saves that do not open the save dialog."), grp_save);
    auto *quality_slider = new ValueSlider(quality_card->controlContainer);
    quality_slider->setRange(1, 100);
    quality_slider->setValue(std::clamp(config->get_screenshot_quality(), 1, 100));
    dialog->set_attr("screenshot_quality_slider", quality_slider);
    quality_card->addControl(quality_slider);
    grp_save->addSettingCard(quality_card);
    // PNG and PDF options act on every save, the save dialog's too, so they do not follow the auto-save format.
    auto *png_card = new SettingCard(FluentIcon::StopWatch, dialog->tr_text("PNG Compression"),
                                     dialog->tr_text("A higher level makes smaller PNG files and saves more slowly."), grp_save);
    auto *png_combo = new ComboBox(png_card->controlContainer);
    for (const auto &[label, value] : {std::make_pair("Low (Faster)", "low"), std::make_pair("Medium", "medium"), std::make_pair("High (Smaller)", "high")})
        png_combo->addItem(dialog->tr_text(label), QString(value));
    png_combo->setCurrentIndex(std::max<int>(0, PNG_COMPRESSIONS.indexOf(config->get_png_compression())));
    dialog->set_attr("png_compression_combo", png_combo);
    png_card->addControl(png_combo);
    grp_save->addSettingCard(png_card);
    auto *pdf_card = new SettingCard(FluentIcon::Document, dialog->tr_text("PDF Page Size"),
                                     dialog->tr_text("A4 shrinks a wide image to fit and splits a long screenshot over several pages."), grp_save);
    auto *pdf_combo = new ComboBox(pdf_card->controlContainer);
    for (const auto &[label, value] : {std::make_pair("Image Size", "image"), std::make_pair("A4 Portrait", "a4_portrait"), std::make_pair("A4 Landscape", "a4_landscape")})
        pdf_combo->addItem(dialog->tr_text(label), QString(value));
    pdf_combo->setCurrentIndex(std::max<int>(0, PDF_PAGE_SIZES.indexOf(config->get_pdf_page_size())));
    dialog->set_attr("pdf_page_size_combo", pdf_combo);
    pdf_card->addControl(pdf_combo);
    grp_save->addSettingCard(pdf_card);
    co_await next_piece;
    dialog->save_filename_patterns = file_names::load(*config);
    auto *names_card = new SettingCard(FluentIcon::Document, dialog->tr_text("File Name Settings"),
                                      dialog->tr_text("Set file names for screenshots, long screenshots, GIFs and videos."), grp_save);
    auto *names_button = new PushButton(dialog->tr_text("Configure"), names_card->controlContainer);
    dialog->set_attr("filename_settings_button", names_button);
    QObject::connect(names_button, &QPushButton::clicked, dialog, [dialog] {
        GuardedDialog<FileNameDialog> editor(*dialog->save_filename_patterns, dialog, dialog->attr<QComboBox>("screenshot_format_combo")->currentData().toString());
        if (exec_dialog(editor.get())) {
            dialog->save_filename_patterns = editor->patterns();
            dialog->schedule_save();
        }
    });
    names_card->addControl(names_button);
    grp_save->addSettingCard(names_card);
    switch_card(dialog, grp_save, FluentIcon::History, "Also Save the Original",
                "When a screenshot with annotations (including mosaic) or a watermark is saved to the save folder, "
                "a copy without them is saved too.",
                config->get_screenshot_save_original_enabled(), "screenshot_save_original_toggle");
    // Writes the file path to the clipboard (CF_HDROP). Only an auto-saved capture has a path,
    // decided in deliver_screenshot; the switches are stored independently, with no UI coupling.
    switch_card(dialog, grp_save, FluentIcon::CommandPrompt, "Write File Path to Clipboard",
                "Lets tools that only recognize a file path (e.g. some terminal apps) paste the screenshot too. Only takes effect when the screenshot is auto-saved.",
                config->get_clipboard_file_reference_enabled(), "clipboard_file_reference_toggle");
    // The window behind Save in the capture toolbar, the pin menu and the clipboard.
    auto *style_card = new SettingCard(FluentIcon::Save, dialog->tr_text("Save Dialog"),
                                       dialog->tr_text("Used when saving a screenshot, a pin or a clipboard image."), grp_save);
    auto *style_combo = new ComboBox(style_card->controlContainer);
    style_combo->addItem(dialog->tr_text("Modern (with preview)"), QString("modern"));
    style_combo->addItem(dialog->tr_text("Classic (system dialog)"), QString("classic"));
    style_combo->setCurrentIndex(std::max(0, style_combo->findData(config->get_save_dialog_style())));
    dialog->set_attr("save_dialog_style_combo", style_combo);
    style_card->addControl(style_combo);
    grp_save->addSettingCard(style_card);
    layout->addWidget(grp_save);
    co_await next_piece;

    layout->addWidget(page_hint(view, dialog->tr_text("💡 Hint: Even with auto-save off, it will be copied to clipboard.")));

    add_upload_group(dialog, view, layout);
    co_await next_piece;

    add_quick_actions_group(dialog, view, layout);
    co_await next_piece;

    // ── Smart selection ──
    auto *grp_smart = new SettingsCardGroup(dialog->tr_text("Smart Selection"), view, "capture");
    // Three levels in one combo rather than a master switch plus a drill-down switch: the
    // configuration has only off / window / element, and two switches would add the invalid
    // "master off, drill-down on" combination.
    auto *mode_card = new SettingCard(FluentIcon::Camera, dialog->tr_text("Detection Precision"),
                                      dialog->tr_text("Snap the selection to the window or control under the cursor. "
                                                      "Control detection reads the accessibility tree and takes longer on large windows."),
                                      grp_smart);
    auto *smart_mode_combo = new ComboBox(mode_card->controlContainer);
    for (const auto &[label, mode] : {std::make_pair("Off", "off"), std::make_pair("Window", "window"), std::make_pair("Control", "element")})
        smart_mode_combo->addItem(dialog->tr_text(label), QString(mode));
    smart_mode_combo->setCurrentIndex(SMART_SELECTION_MODES.indexOf(config->get_smart_selection_mode()));
    dialog->set_attr("smart_mode_combo", smart_mode_combo);
    mode_card->addControl(smart_mode_combo);
    grp_smart->addSettingCard(mode_card);
    // Only control detection reads other programs, so the list shows with it.
    dialog->smart_selection_excluded_programs = config->get_smart_selection_excluded_programs();
    auto *excluded_card = new SettingCard(FluentIcon::Application, dialog->tr_text("Excluded Programs"),
                                          dialog->tr_text("Control detection selects only the windows of these programs."), grp_smart);
    auto *excluded_button = new PushButton(dialog->tr_text("Manage"), excluded_card->controlContainer);
    dialog->set_attr("smart_excluded_button", excluded_button);
    QObject::connect(excluded_button, &QPushButton::clicked, dialog, [dialog] {
        GuardedDialog<ExcludedProgramsDialog> editor(*dialog->smart_selection_excluded_programs, dialog);
        if (exec_dialog(editor.get())) {
            dialog->smart_selection_excluded_programs = editor->programs();
            dialog->schedule_save();
        }
    });
    excluded_card->addControl(excluded_button);
    grp_smart->addSettingCard(excluded_card);
    auto *auto_exclude_card = new SubSwitchSettingCard(dialog->tr_text("Exclude Automatically"),
                                                       dialog->tr_text("Adds programs that crash or freeze while their controls are read."), grp_smart);
    auto_exclude_card->setChecked(config->get_smart_selection_auto_exclude());
    dialog->set_attr("smart_auto_exclude_toggle", auto_exclude_card);
    grp_smart->addSettingCard(auto_exclude_card);
    const auto show_exclusions = [grp_smart, excluded_card, auto_exclude_card, smart_mode_combo] {
        const bool element = smart_mode_combo->currentData().toString() == "element";
        grp_smart->setCardVisible(excluded_card, element);
        grp_smart->setCardVisible(auto_exclude_card, element);
    };
    QObject::connect(smart_mode_combo, &QComboBox::currentIndexChanged, grp_smart, show_exclusions);
    show_exclusions();
    switch_card(dialog, grp_smart, FluentIcon::Sync, "Selection Switch Animation", "Slide the selection when it moves from one window or control to another.",
                config->get_smart_selection_animation(), "smart_animation_toggle");
    layout->addWidget(grp_smart);
    co_await next_piece;

    // ── Appearance ──
    auto *grp_appearance = new SettingsCardGroup(dialog->tr_text("Appearance"), view, "capture");
    build_appearance_section(dialog, grp_appearance);
    layout->addWidget(grp_appearance);
    co_await next_piece;

    // ── Magnifier ──
    auto *grp_magnifier = new SettingsCardGroup(dialog->tr_text("Magnifier"), view, "capture");
    switch_card(dialog, grp_magnifier, FluentIcon::Search, "Show Magnifier", "Follows the cursor while selecting, and picks the color under it.",
                config->get_magnifier_enabled(), "magnifier_enabled_toggle");
    switch_card(dialog, grp_magnifier, FluentIcon::Layout, "Pixel Grid",
                "Outline each pixel in the magnified view. Hidden at low zoom, where the lines would cover the pixels.",
                config->get_magnifier_grid(), "magnifier_grid_toggle");
    switch_card(dialog, grp_magnifier, FluentIcon::Camera, "Show Selection",
                "Dim what lies outside the selection and draw its edge in the magnified view, to line the edge up pixel by pixel.",
                config->get_magnifier_selection(), "magnifier_selection_toggle");
    switch_card(dialog, grp_magnifier, FluentIcon::Info, "Shortcut Hint",
                "Show the switch-format and copy-color shortcuts under the readings. Off makes the magnifier shorter.",
                config->get_magnifier_hint(), "magnifier_hint_toggle");
    // Formats can be checked several at a time and added, which a combo cannot hold, so they
    // get their own window; the result is kept on the dialog and saved when it closes.
    auto *formats_card = new SettingCard(FluentIcon::Palette, dialog->tr_text("Color Formats"),
                                         dialog->tr_text("Which formats Shift cycles through on the magnifier, for C to copy."), grp_magnifier);
    dialog->magnifier_color_formats = color_formats::load(config);
    auto *manage_btn = new PushButton(dialog->tr_text("Manage Color Formats"), formats_card->controlContainer);
    QObject::connect(manage_btn, &QPushButton::clicked, dialog, [dialog] { manage_color_formats(dialog); });
    dialog->set_attr("magnifier_color_formats_btn", manage_btn);
    formats_card->addControl(manage_btn);
    grp_magnifier->addSettingCard(formats_card);
    layout->addWidget(grp_magnifier);
    co_await next_piece;

    // ── OCR ──
    auto *grp_ocr = new SettingsCardGroup(dialog->tr_text("Text Recognition"), view, "capture");
    dialog->set_attr("ocr_settings_group", grp_ocr);
    auto *ocr_engine_card = new SettingCard(FluentIcon::Font, dialog->tr_text("OCR Engine"), dialog->tr_text("Switch OCR engines here."), grp_ocr);
    auto *ocr_engine_combo = new ComboBox(ocr_engine_card->controlContainer);
    dialog->set_attr("ocr_engine_combo", ocr_engine_combo);
    fill_ocr_engines(dialog, config->get_ocr_engine(), config->get_ppocr_model());
    QObject::connect(ocr_engine_combo, &QComboBox::activated, dialog, [dialog] { on_ocr_engine_activated(dialog); });
    ocr_engine_card->addControl(ocr_engine_combo);
    grp_ocr->addSettingCard(ocr_engine_card);

    // The PP-OCR code is always built in; only models/ and onnxruntime.dll may be missing, so the
    // manager card always shows (the reference shows it whenever ppocr_rust is installed).
    // "Download more models..." at the end of the combo opens the same window.
    auto *manage_card = new SettingCard(FluentIcon::Download, dialog->tr_text("Manage OCR Models"),
                                        dialog->tr_text("Download text and formula models or add your own PP-OCR model."), grp_ocr);
    auto *manage_models_btn = new PushButton(dialog->tr_text("Manage Models"), manage_card->controlContainer);
    QObject::connect(manage_models_btn, &QPushButton::clicked, dialog, [dialog] { open_model_manager(dialog); });
    manage_card->addControl(manage_models_btn);
    grp_ocr->addSettingCard(manage_card);
    auto *release_card = new SwitchSettingCard(FluentIcon::StopWatch, dialog->tr_text("Release Text Recognition Models When Idle"),
                                               dialog->tr_text("Frees the models after 30 minutes without text recognition to use less memory. "
                                                               "The next recognition then takes a little longer."),
                                               grp_ocr);
    release_card->setChecked(config->get_ocr_release_when_idle());
    dialog->behavior_controls.emplace_back("ocr_release_when_idle", release_card);
    grp_ocr->addSettingCard(release_card);

    auto *ocr_position_card = new SettingCard(FluentIcon::Layout, dialog->tr_text("OCR Result Window Position"), dialog->tr_text("Where text and formula recognition results appear."), grp_ocr);
    auto *position_combo = new ComboBox(ocr_position_card->controlContainer);
    // The labels follow OCR_RESULT_POSITIONS.
    const char *position_labels[] = {"Capture display center", "Primary display center", "Beside capture area", "Near cursor", "Last position"};
    for (int i = 0; i < OCR_RESULT_POSITIONS.size(); ++i) position_combo->addItem(dialog->tr_text(position_labels[i]), OCR_RESULT_POSITIONS[i]);
    position_combo->setCurrentIndex(OCR_RESULT_POSITIONS.indexOf(config->get_ocr_result_position()));
    dialog->set_attr("ocr_result_position_combo", position_combo);
    ocr_position_card->addControl(position_combo);
    grp_ocr->addSettingCard(ocr_position_card);
    // The result windows turn these on as well, and from then on stay away, so each description says what happens while it is on.
    switch_card(dialog, grp_ocr, FluentIcon::Document, "Copy Text or Formula Results Directly",
                "Copy recognized text or LaTeX to the clipboard without opening the result window.",
                config->get_ocr_copy_directly_enabled(), "ocr_copy_directly_toggle", &ToolSettingsManager::ocr_copy_directly_enabled_changed);
    switch_card(dialog, grp_ocr, FluentIcon::Search, "Copy a Single Code Directly",
                "When only one QR code or barcode is found, copy its content instead of opening the result window. Multiple codes still open it.",
                config->get_barcode_copy_single_enabled(), "barcode_copy_single_toggle", &ToolSettingsManager::barcode_copy_single_enabled_changed);
    auto *unavailable_card = new SettingCard(FluentIcon::Info, dialog->tr_text("Text recognition unavailable"),
                                             dialog->tr_text("Install the Snipping Tool from the Microsoft Store or download the full version."), grp_ocr);
    dialog->set_attr("ocr_unavailable_card", unavailable_card);
    grp_ocr->addSettingCard(unavailable_card);
    grp_ocr->setCardVisible(unavailable_card, false);
    ensure_ocr_refresh(dialog);
    layout->addWidget(grp_ocr);
    co_await next_piece;

    // ── Recording ──
    auto *grp_record = new SettingsCardGroup(dialog->tr_text("Screen Recording"), view, "capture");
    dialog->set_attr("recording_group", grp_record);
    auto *location_card = new SettingCard(FluentIcon::Folder, dialog->tr_text("Save Location"), QString(), grp_record);
    auto *location_combo = choice_combo(dialog, location_card, "recording_save_location",
                                        {{dialog->tr_text("Same as Images"), QString("screenshot")}, {dialog->tr_text("Ask Every Time"), QString("ask")},
                                         {dialog->tr_text("Custom…"), QString("custom")}});
    dialog->recording_save_folder = config->get_recording_save_path();
    dialog->set_attr("recording_location_card", location_card);
    dialog->set_attr("recording_location_combo", location_combo);
    location_combo->setProperty("shown", location_combo->currentData());
    QObject::connect(location_combo, &QComboBox::currentIndexChanged, dialog, [dialog, location_combo] {
        location_combo->setProperty("before", location_combo->property("shown"));
        location_combo->setProperty("shown", location_combo->currentData());
        // A person's pick is followed at once by activated, which tells switching to Custom from picking it again.
        location_combo->setProperty("switched", true);
        QTimer::singleShot(0, location_combo, [location_combo] { location_combo->setProperty("switched", false); });
        show_recording_folder(dialog);
    });
    // Custom asks for the folder each time it is picked; cancelling a switch to it goes back to the choice before.
    QObject::connect(location_combo, &QComboBox::activated, dialog, [dialog, location_combo](int index) {
        if (location_combo->itemData(index).toString() != "custom") return;
        const bool switched = location_combo->property("switched").toBool();
        const QString current = *dialog->recording_save_folder;
        const QPointer<QComboBox> alive(location_combo);
        const QString folder = get_existing_directory(dialog, dialog->tr_text("Select Recording Save Folder"),
                                                      current.isEmpty() ? dialog->config_manager->get_screenshot_save_path() : current);
        // The settings window can go while the folder dialog is open.
        if (!alive) return;
        if (!folder.isEmpty()) {
            dialog->recording_save_folder = QDir::toNativeSeparators(folder);
            show_recording_folder(dialog);
            dialog->schedule_save();
        } else if (switched || current.isEmpty()) {
            const int before = location_combo->findData(location_combo->property("before"));
            location_combo->setCurrentIndex(before >= 0 && before != index ? before : location_combo->findData(QString("screenshot")));
        }
    });
    grp_record->addSettingCard(location_card);
    show_recording_folder(dialog);
    auto *record_hide_card = new SwitchSettingCard(FluentIcon::Camera, dialog->tr_text("Toolbar Invisible to Screen Capture"),
                                                   dialog->tr_text("Keeps the recording toolbar, its panels and menus out of the recording while they sit inside the recording area, such as when recording the full screen; you still see them. Turn off to record them too."),
                                                   grp_record);
    record_hide_card->setChecked(config->get_recording_hide_toolbar_in_captures());
    dialog->behavior_controls.emplace_back("recording_hide_toolbar_in_captures", record_hide_card);
    grp_record->addSettingCard(record_hide_card);
    layout->addWidget(grp_record);
    co_await next_piece;

    // ── Watermark ── (text and style are edited in the capture toolbar's watermark panel)
    auto *grp_watermark = new SettingsCardGroup(dialog->tr_text("Watermark"), view, "capture");
    switch_card(dialog, grp_watermark, FluentIcon::Sparkle, "Add the Last Watermark Automatically",
                "If the last screenshot ended with a watermark, the next one gets the same watermark "
                "with the time updated; otherwise none is added. Screenshots taken with mouse shortcuts follow the same rule.",
                config->get_screenshot_watermark_auto(), "watermark_auto_toggle");
    layout->addWidget(grp_watermark);
    co_await next_piece;

    // ── Full-screen capture ── (its hotkey is on the hotkey page)
    auto *grp_full = new SettingsCardGroup(dialog->tr_text("Full-Screen Capture"), view, "capture");
    auto *full_action = new SettingCard(FluentIcon::Camera, dialog->tr_text("After Capture"), QString(), grp_full);
    choice_combo(dialog, full_action, "fullscreen_capture_action",
                 {{dialog->tr_text("Copy (Follow Auto-Save)"), QString("copy")}, {dialog->tr_text("Copy Only"), QString("copy_only")},
                  {dialog->tr_text("Save to File"), QString("quick_save")},
                  {dialog->tr_text("Copy and Save"), QString("copy_save")}, {dialog->tr_text("Pin to Screen"), QString("pin")},
                  {dialog->tr_text("Open in Editor"), QString("edit")}});
    grp_full->addSettingCard(full_action);
    const std::tuple<FluentIcon, const char *, QString, bool> full_switches[] = {
        {FluentIcon::Volume, "Play a Sound", "fullscreen_capture_sound", config->get_fullscreen_capture_sound()},
        {FluentIcon::Message, "Show a Message", "fullscreen_capture_toast", config->get_fullscreen_capture_toast()},
        {FluentIcon::Game, "Keep Working While Gaming", "fullscreen_capture_in_games", config->get_fullscreen_capture_in_games()},
    };
    for (const auto &[icon, title, key, checked] : full_switches) {
        auto *card = new SwitchSettingCard(icon, dialog->tr_text(title), QString(), grp_full);
        card->setChecked(checked);
        dialog->behavior_controls.emplace_back(key, card);
        grp_full->addSettingCard(card);
    }
    layout->addWidget(grp_full);
    co_await next_piece;
    layout->addStretch();
    scroll->setWidget(view);
    co_return scroll;
}

QString ocr_selection(const QComboBox *combo) {
    const QString data = combo->currentData().toString();
    return data == MANAGE_MODELS ? combo->property("selected").toString() : data;
}

std::pair<QString, std::optional<QString>> ocr_choice(const QString &data) {
    if (data.startsWith(PPOCR_PREFIX)) return {OCRManager::ENGINE_PP_RUST, data.mid(PPOCR_PREFIX.size())};
    return {data, std::nullopt};
}

void fill_ocr_engines(SettingsDialog *dialog, const QString &engine, const QString &model_id) {
    auto *combo = dialog->attr<QComboBox>("ocr_engine_combo");
    if (!combo) return;
    struct Item {
        QString label, data;
        bool enabled;
    };
    std::vector<Item> items;
    if (combo->property("has_oneocr").toBool()) items.push_back({dialog->tr_text("Snipping Tool OCR"), OCRManager::ENGINE_ONEOCR, true});
    // Models also need models/onnxruntime.dll; without it they are listed but cannot be picked.
    const bool runtime_ready = combo->property("runtime_ready").toBool();
    QHash<QString, int> order;
    const auto catalog = combo->property("catalog_models").toJsonArray();
    for (int i = 0; i < catalog.size(); ++i) order.insert(catalog[i].toObject().value("id").toString(), i);
    std::vector<QJsonObject> models;
    for (const auto &value : combo->property("installed_models").toJsonArray()) models.push_back(value.toObject());
    std::stable_sort(models.begin(), models.end(), [&](const QJsonObject &a, const QJsonObject &b) {
        return order.value(a.value("catalog_id").toString(), catalog.size()) < order.value(b.value("catalog_id").toString(), catalog.size());
    });
    for (const auto &model : models) items.push_back({model.value("name").toString(), PPOCR_PREFIX + model.value("id").toString(), runtime_ready});
    const bool any = std::any_of(items.begin(), items.end(), [](const Item &item) { return item.enabled; });
    items.insert(items.begin(), {dialog->tr_text("Auto (Recommended)"), OCRManager::ENGINE_AUTO, any});
    const QString selected = engine == OCRManager::ENGINE_PP_RUST ? PPOCR_PREFIX + model_id : engine;
    if (std::none_of(items.begin(), items.end(), [&](const Item &item) { return item.data == selected; })) {
        const QString name = engine == OCRManager::ENGINE_PP_RUST ? (model_id.isEmpty() ? QString("PP-OCRv6 small") : model_id) : dialog->tr_text("Snipping Tool OCR");
        items.push_back({dialog->tr_text("%1 (not installed)").replace("%1", name), selected, false});
    }
    const QSignalBlocker blocker(combo);
    combo->clear();
    auto *model = qobject_cast<QStandardItemModel *>(combo->model());
    for (const auto &item : items) {
        combo->addItem(item.label, item.data);
        if (model) model->item(combo->count() - 1)->setEnabled(item.enabled);
    }
    combo->insertSeparator(combo->count());
    combo->addItem(dialog->tr_text("Download more models..."), MANAGE_MODELS);
    combo->setCurrentIndex(combo->findData(selected));
    combo->setProperty("selected", selected);
}
}
