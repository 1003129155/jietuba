#include "core/constants.h"
#include "canvas/selection_model.h"
#include "core/last_capture_region.h"
#include "ui/toolbar_layout.h"
#include "settings/tool_settings.h"
#include "core/ui_scale.h"
#include "canvas/export.h"
#include "settings/color_formats.h"
#include "core/save.h"
#include "app/settings_ui/dialog.h"
#include <QThreadPool>
#include <QSemaphore>
#include <QCryptographicHash>
#include <QGraphicsPixmapItem>
#include <QGraphicsRectItem>
#include <QFile>
#include <QImageReader>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QDir>

using namespace jietuba;
namespace {
QJsonArray rect(const QRectF &r) { return {r.x(), r.y(), r.width(), r.height()}; }
QRectF rectangle(const QJsonValue &v) {
    const auto a = v.toArray();
    return {a[0].toDouble(), a[1].toDouble(), a[2].toDouble(), a[3].toDouble()};
}
// Defaults C++ changed in 2.2.2: Ctrl+1 to Ctrl+5 in the hotkey page's order.
#ifdef Q_OS_MACOS
// Control+Option there.
const QHash<QString, const char *> HOTKEY_DEFAULTS_SINCE_222 = {
    {"clipboard_hotkey_3", ""}, {"hotkey", "alt+win+1"}, {"clipboard_hotkey", "alt+win+3"}, {"pin_clipboard_hotkey", "alt+win+2"}, {"translation_hotkey", "alt+win+4"},
    {"quick_capture_pin", "alt+win+dragleft"}};
#else
const QHash<QString, const char *> HOTKEY_DEFAULTS_SINCE_222 = {
    {"clipboard_hotkey", "ctrl+3"}, {"pin_clipboard_hotkey", "ctrl+2"}, {"translation_hotkey", "ctrl+4"}};
#endif
// Defaults C++ changed in 2.2.5: the settings window is built when first opened.
#ifdef Q_OS_MACOS
const QHash<QString, bool> SWITCH_DEFAULTS_SINCE_225 = {{"preload_settings", false}, {"clipboard_take_over_win_v", false}, {"clipboard_file_reference_enabled", false}};
#else
const QHash<QString, bool> SWITCH_DEFAULTS_SINCE_225 = {{"preload_settings", false}};
#endif
// Defaults C++ changed in 2.2.6: Shift lines snap every 15 degrees.
const QHash<QString, int> NUMBER_DEFAULTS_SINCE_226 = {{"shift_line_angle", 15}};
}
class ParityTests : public QObject {
    Q_OBJECT
    QJsonObject fixtures_;
private slots:
    void initTestCase() {
        QFile file(JIETUBA_FIXTURE_PATH);
        QVERIFY(file.open(QIODevice::ReadOnly));
        fixtures_ = QJsonDocument::fromJson(file.readAll()).object();
        QVERIFY(!fixtures_.isEmpty());
    }
    void selectionStateAndSignalTrace() {
        for (const auto &sequence : fixtures_["selection"].toArray()) {
            SelectionModel model;
            QJsonArray events;
            auto record = [&](const QString &signal, QJsonValue value) {
                events.append(QJsonObject{{"signal", signal}, {"value", value},
                    {"active", model.is_active()}, {"confirmed", model.is_confirmed()}, {"dragging", model.is_dragging()}});
            };
            connect(&model, &SelectionModel::rectChanged, this, [&](QRectF r) { record("rect", rect(r)); });
            connect(&model, &SelectionModel::confirmed, this, [&](QRectF r) { record("confirmed", rect(r)); });
            connect(&model, &SelectionModel::draggingChanged, this, [&](bool v) { record("dragging", v); });
            for (const auto &v : sequence.toArray()) {
                const auto expected = v.toObject(), action = expected["action"].toObject();
                const auto op = action["op"].toString();
                events = {};
                QJsonValue caller(QJsonValue::Null);
                if (op == "set") { auto r = rectangle(action["rect"]); model.set_rect(r); caller = rect(r); }
                else if (op == "initialize") model.initialize_confirmed_rect(rectangle(action["rect"]));
                else if (op == "activate") model.activate();
                else if (op == "deactivate") model.deactivate();
                else if (op == "confirm") model.confirm();
                else if (op == "normalize") model.normalize();
                else if (op == "start_dragging") model.start_dragging();
                else if (op == "stop_dragging") model.stop_dragging();
                else if (op == "mutate_copy") { auto r = model.rect(); r.setWidth(999); }
                else QFAIL("Unknown oracle action");
                QCOMPARE(caller, expected["caller"]);
                QCOMPARE(rect(model.rect()), expected["rect"].toArray());
                QCOMPARE(model.is_active(), expected["active"].toBool());
                QCOMPARE(model.is_confirmed(), expected["confirmed"].toBool());
                QCOMPARE(model.is_dragging(), expected["dragging"].toBool());
                QCOMPARE(model.is_empty(), expected["empty"].toBool());
                QCOMPARE(events, expected["events"].toArray());
            }
        }
    }
    void lastRegionCopiesAndLifetime() {
        reset_last_region_for_test();
        QVERIFY(!get_last_region());
        QRect input(-400, -200, 300, 200);
        set_last_region(input);
        input.setWidth(999);
        QCOMPARE(get_last_region()->width(), 300);
        auto output = get_last_region();
        output->setHeight(999);
        QCOMPARE(get_last_region()->height(), 200);
        set_last_region({500, 500, 50, 50});
        QCOMPARE(*get_last_region(), QRect(500, 500, 50, 50));
        // Do not normalize invalid rectangles: the Python module is a value store.
        set_last_region({-100, 20, -5, 0});
        QCOMPARE(*get_last_region(), QRect(-100, 20, -5, 0));
        reset_last_region_for_test();
    }
    void toolbarNormalization() {
        for (const auto &v : fixtures_["layout"].toArray()) {
            const auto row = v.toObject();
            // Quick save and upload came after the reference froze, so its answers lack them: they follow save, folded.
            // The reference also folded recognize text by default; now shown, so a mode it filled in becomes show.
            const auto input = QJsonDocument::fromJson(row["input_json"].toString().toUtf8()).array();
            bool recognize_set = false;
            for (const auto &value : input) {
                const auto entry = value.toArray();
                if (entry.size() != 2 || entry[0].toString() != "text_recognize") continue;
                recognize_set = QStringList{"show", "more", "hide"}.contains(entry[1].toString());
                break;
            }
            QJsonArray expected;
            for (const auto &entry : row["expected"].toArray()) {
                if (entry.toArray()[0].toString() == "text_recognize" && !recognize_set) {
                    QCOMPARE(entry.toArray()[1].toString(), QString("more"));
                    expected.append(QJsonArray{"text_recognize", "show"});
                    continue;
                }
                expected.append(entry);
                if (entry.toArray()[0].toString() == "scan_code") expected.append(QJsonArray{"formula_recognize", "more"});
                // Collage came after the reference froze: it follows gif, folded.
                if (entry.toArray()[0].toString() == "gif") expected.append(QJsonArray{"collage", "more"});
                if (entry.toArray()[0].toString() != "save") continue;
                expected.append(QJsonArray{"quick_save", "more"});
                expected.append(QJsonArray{"upload", "more"});
            }
            QCOMPARE(toolbar_layout::normalize_layout_json(row["input_json"].toString().toUtf8()), expected);
        }
    }
    void pinToolbarNormalization() {
        for (const auto &v : fixtures_["pin_layout"].toArray()) {
            const auto row = v.toObject();
            // Translate came to pins after the reference froze, so its answers lack it: it follows copy, folded.
            // Quick save and upload came later still: they follow save, folded.
            QJsonArray expected;
            for (const auto &entry : row["expected"].toArray()) {
                expected.append(entry);
                if (entry.toArray()[0].toString() == "save") {
                    expected.append(QJsonArray{"quick_save", "more"});
                    expected.append(QJsonArray{"upload", "more"});
                }
                if (entry.toArray()[0].toString() == "copy") expected.append(QJsonArray{"screenshot_translate", "more"});
            }
            QCOMPARE(toolbar_layout::normalize_layout_json(row["input_json"].toString().toUtf8(), toolbar_layout::PIN), expected);
        }
    }
    void scaleRoundingAndDpi() {
        for (const auto &v : fixtures_["scale"].toArray()) {
            const auto row = v.toObject();
            QCOMPARE(UIScaleManager::normalize_percent(row["input"].toVariant()), row["expected"].toInt());
        }
        UIScaleManager scale;
        DialogScaleManager dialog;
        for (const auto &v : fixtures_["pixels"].toArray()) {
            const auto row = v.toObject();
            scale.set_percent(row["percent"].toInt());
            dialog.set_percent(row["percent"].toInt());
            QCOMPARE(scale.px(row["base"].toDouble()), row["px"].toInt());
            QCOMPARE(dialog.px(row["base"].toDouble()), row["px"].toInt());
            QCOMPARE(scale.pxf(row["base"].toDouble()), row["pxf"].toDouble());
        }
        for (const auto &v : fixtures_["dpi"].toArray()) {
            const auto row = v.toObject();
            QCOMPARE(recommended_scale_percent(row["input"].toVariant()), row["expected"].toInt());
        }
    }
    void settingsWindowSize() {
        const auto cases = fixtures_["settings_window_size"].toArray();
        QVERIFY(!cases.isEmpty());
        for (const auto &v : cases) {
            const auto row = v.toObject();
            const auto available = row["available"].toArray();
            const auto expected = row["expected"].toArray();
            QCOMPARE(settings_window_size(available[0].toInt(), available[1].toInt(), row["percent"].toInt() / 100.0),
                     QSize(expected[0].toInt(), expected[1].toInt()));
        }
    }
    void defaultsAndToolCoercion() {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("defaults.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        const auto app = fixtures_["app_reads"].toObject();
        for (auto it = app.begin(); it != app.end(); ++it) {
            if (it.key() == "screenshot_save_path") {
                QCOMPARE(config.get_app_setting(it.key()).toString(), QDir::toNativeSeparators(QDir::homePath() + "/Pictures/jietuba_photos"));
            } else if (const auto changed = HOTKEY_DEFAULTS_SINCE_222.find(it.key()); changed != HOTKEY_DEFAULTS_SINCE_222.end()) {
                QCOMPARE(config.get_app_setting(it.key()).toString(), QString(changed.value()));
            } else if (const auto changed_switch = SWITCH_DEFAULTS_SINCE_225.find(it.key()); changed_switch != SWITCH_DEFAULTS_SINCE_225.end()) {
                QCOMPARE(config.get_app_setting(it.key()).toBool(), changed_switch.value());
            } else if (const auto changed_number = NUMBER_DEFAULTS_SINCE_226.find(it.key()); changed_number != NUMBER_DEFAULTS_SINCE_226.end()) {
                QCOMPARE(config.get_app_setting(it.key()).toInt(), changed_number.value());
            } else if (it.key() == "log_dir") {
                // The fixture holds a placeholder: the folder depends on the machine.
                QCOMPARE(config.get_app_setting(it.key()).toString(), QDir::toNativeSeparators(get_log_dir()));
            } else {
                const auto actual = QJsonValue::fromVariant(config.get_app_setting(it.key()));
                QVERIFY2(actual == it.value(), qPrintable(it.key() + ": " + QString::fromUtf8(QJsonDocument(QJsonArray{actual, it.value()}).toJson())));
            }
        }
        int index = 0;
        for (const auto &v : fixtures_["tool_coercion"].toArray()) {
            const auto row = v.toObject();
            QSettings qs(temp.filePath(QString("coerce%1.ini").arg(index++)), QSettings::IniFormat);
            const auto tool = row["tool"].toString(), key = row["key"].toString();
            qs.setValue("tools/" + tool + "/" + key, row["raw"].toVariant());
            ToolSettingsManager model(qs);
            QCOMPARE(QJsonValue::fromVariant(model.get_setting(tool, key)), row["expected"]);
        }
    }
    void configurationKeysPersistenceAndSignals() {
        QTemporaryDir temp;
        QSettings qs(temp.filePath("config.ini"), QSettings::IniFormat);
        ToolSettingsManager model(qs);
        QSignalSpy spy(&model, &ToolSettingsManager::settings_changed);
        model.set_setting("pen", "stroke_width", 21, false);
        QCOMPARE(spy.count(), 1);
        QVERIFY(!qs.contains("tools/pen/stroke_width"));
        model.save_all();
        QCOMPARE(qs.value("tools/pen/stroke_width").toInt(), 21);
        model.set_setting("missing", "stroke_width", 1);
        QCOMPARE(spy.count(), 1);
        model.reset_tool("pen");
        QCOMPARE(model.get_stroke_width("pen"), 12.0);
        QCOMPARE(spy.count(), 2);
        model.set_app_setting("pin_auto_toolbar", false);
        QVERIFY(qs.contains("pin/auto_toolbar"));
        QVERIFY(!qs.contains("app/pin_auto_toolbar"));
        model.set_inapp_shortcut("inapp_confirm", "ctrl+enter");
        QCOMPARE(qs.value("inapp/inapp_confirm").toString(), QString("ctrl+enter"));
        // By name, a setting goes where its typed accessor reads it.
        model.set_app_setting("clipboard_enabled", false);
        QVERIFY(qs.contains("clipboard/enabled"));
        QVERIFY(!model.get_clipboard_enabled());
        QCOMPARE(ToolSettingsManager::app_setting_path("pin_zoom_step"), QString("pin/zoom_step"));
        QCOMPARE(ToolSettingsManager::app_setting_path("not_in_the_table"), QString("app/not_in_the_table"));
        model.import_settings({{"pen", QVariantMap{{"stroke_width", 8}, {"unknown", 99}}}});
        QCOMPARE(model.get_stroke_width("pen"), 8.0);
        QCOMPARE(model.get_setting("pen", "unknown").toInt(), 99);
        qs.sync();
        ToolSettingsManager reopened(qs);
        QCOMPARE(reopened.get_stroke_width("pen"), 8.0);
    }
    void exactGeneratedAccessors() {
        QTemporaryDir temp;
        QSettings qs(temp.filePath("accessors.ini"), QSettings::IniFormat);
        ToolSettingsManager config(qs);
        // The fixture names the reference's methods: get_<accessor> and set_<accessor>.
        const auto expected = fixtures_["accessor_reads"].toObject();
        QVERIFY(!expected.isEmpty());
        for (auto it = expected.begin(); it != expected.end(); ++it) {
            const auto actual = config.accessor_value(it.key().mid(4));
            QVERIFY2(actual, qPrintable(it.key()));
            // The fixture holds a placeholder for the log folder; the real one depends on the machine.
            if (it.key() == "get_log_dir") QCOMPARE(actual->toString(), QDir::toNativeSeparators(get_log_dir()));
            else if (HOTKEY_DEFAULTS_SINCE_222.contains(it.key().mid(4))) QCOMPARE(actual->toString(), QString(HOTKEY_DEFAULTS_SINCE_222.value(it.key().mid(4))));
            else if (SWITCH_DEFAULTS_SINCE_225.contains(it.key().mid(4))) QCOMPARE(actual->toBool(), SWITCH_DEFAULTS_SINCE_225.value(it.key().mid(4)));
            else QVERIFY2(QJsonValue::fromVariant(*actual) == it.value(), qPrintable(it.key()));
        }
        for (const auto &v : fixtures_["accessor_setters"].toArray()) {
            const auto row = v.toObject();
            QVERIFY(config.set_accessor_value(row["name"].toString().mid(4), row["input"].toVariant()));
            QCOMPARE(QJsonValue::fromVariant(qs.value(row["path"].toString())), row["stored"]);
        }
        QVERIFY(!config.set_accessor_value("not-a-source-method", true));
        QVERIFY(!config.accessor_value("not-a-source-method"));
        // Options are defaults only.
        QVERIFY(!config.set_accessor_value("gif_fps_options", QVariantList{1}));
    }
    void firstRunAndIndependentScales() {
        QTemporaryDir temp;
        QSettings qs(temp.filePath("scale.ini"), QSettings::IniFormat);
        ToolSettingsManager config(qs);
        QCOMPARE(*apply_first_run_scale_defaults(config, 120), 125);
        config.set_app_setting("ui_scale_percent", 90);
        QCOMPARE(*apply_first_run_scale_defaults(config, 144), 125);
        QCOMPARE(config.get_app_setting("ui_scale_percent").toInt(), 90);
        QCOMPARE(config.get_app_setting("dialog_scale_percent").toInt(), 125);
        UIScaleManager scale;
        DialogScaleManager dialog;
        scale.init(&config);
        dialog.init(&config);
        QSignalSpy spy(&scale, &UIScaleManager::scale_changed);
        QVERIFY(!scale.set_percent(90));
        QVERIFY(scale.set_percent(150));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(dialog.percent(), 125);
        config.mark_as_run();
        QVERIFY(!apply_first_run_scale_defaults(config, 168));
        QWidget plain;
        QCOMPARE(widget_scaled(&plain, 2.5), 2); // ties-to-even, not qRound
        plain.setProperty("dialog_scale_factor", 1.5);
        QCOMPARE(widget_scaled(&plain, 3), 4);
        plain.setProperty("dialog_scale_factor", "invalid");
        QCOMPARE(widget_scaled(&plain, 3), 3);
        plain.setProperty("dialog_scale_factor", "0");
        QCOMPARE(widget_scaled(&plain, 3), 1);
        plain.setProperty("dialog_scale_factor", 0);
        QCOMPARE(widget_scaled(&plain, 3), 3);
    }
    void exportPixelsAndVisibility() {
        for (const auto &v : fixtures_["exports"].toArray()) {
            const auto row = v.toObject();
            QGraphicsScene scene;
            scene.setSceneRect(-50, -30, 32, 24);
            SelectionModel model;
            QImage image(32, 24, QImage::Format_ARGB32_Premultiplied);
            for (int y = 0; y < 24; ++y) for (int x = 0; x < 32; ++x) {
                image.setPixelColor(x, y, QColor((x * 17) % 256, (y * 23) % 256, (x + y) * 4, 255));
            }
            auto *background = scene.addPixmap(QPixmap::fromImage(image));
            background->setOffset(-50, -30);
            background->setZValue(0);
            auto *drawing = scene.addRect(QRectF(-45, -26, 8, 6), QPen(Qt::NoPen), QBrush(QColor(255, 0, 0, 128)));
            drawing->setZValue(20);
            auto *hidden = scene.addRect(QRectF(-40, -20, 6, 4), QPen(Qt::NoPen), QBrush(Qt::blue));
            hidden->setVisible(false);
            ExportService service(scene, model, background);
            const auto region = rectangle(row["region"]);
            for (const auto &kind : {QString("composite"), QString("base")}) {
                const auto result = kind == "base" ? service.export_base_image_only(region) : service.export_image(region);
                const auto expected = row[kind].toObject();
                QCOMPARE(result.width(), expected["width"].toInt());
                QCOMPARE(result.height(), expected["height"].toInt());
                const auto hash = result.isNull() ? QString() : QString::fromLatin1(QCryptographicHash::hash(
                    QByteArrayView(reinterpret_cast<const char *>(result.constBits()), result.sizeInBytes()), QCryptographicHash::Sha256).toHex());
                QCOMPARE(hash, expected["sha256"].toString());
            }
            QCOMPARE(drawing->isVisible(), row["drawing_visible"].toBool());
            QCOMPARE(hidden->isVisible(), row["hidden_visible"].toBool());
            QCOMPARE(service.get_result_pixmap().size(), QSize(32, 24));
        }
    }
    void colorFormatsAndLegacyPersistence() {
        for (const auto &v : fixtures_["color_render"].toArray()) {
            const auto row = v.toObject();
            const auto rgb = row["rgb"].toArray();
            const QColor color(rgb[0].toInt(), rgb[1].toInt(), rgb[2].toInt());
            QJsonArray actual;
            for (const auto &format : color_formats::default_formats()) actual.append(format.render(color));
            QCOMPARE(actual, row["expected"].toArray());
        }
        QTemporaryDir temp;
        int index = 0;
        for (const auto &v : fixtures_["color_loading"].toArray()) {
            const auto row = v.toObject();
            QSettings qs(temp.filePath(QString("color%1.ini").arg(index++)), QSettings::IniFormat);
            ToolSettingsManager config(qs);
            config.set_magnifier_color_formats(row["raw"].toString());
            config.set_magnifier_color_copy_format(row["legacy"].toString());
            const auto result = color_formats::load(&config);
            QJsonArray actual;
            for (const auto &format : result) actual.append(QJsonObject{{"name", format.name},
                {"template", format.template_string}, {"enabled", format.enabled}});
            QCOMPARE(actual, row["expected"].toArray());
            color_formats::save(&config, result);
            QCOMPARE(config.get_magnifier_color_formats(), row["saved"].toString());
        }
    }
    void saveFormatLimitsAndPdfPixels() {
        for (const auto &v : fixtures_["save_formats"].toArray()) {
            const auto row = v.toObject();
            QCOMPARE(SaveService::format_for_size(row["format"].toString(), row["width"].toInt(),
                row["height"].toInt(), SaveOptions{.pdf_dpi = row["dpi"].toInt()}), row["expected"].toString());
        }
        for (const auto &v : fixtures_["pdf_flatten"].toArray()) {
            const auto row = v.toObject();
            QImage image(4, 3, QImage::Format_ARGB32);
            image.fill(QColor(255, 40, 80, row["alpha"].toInt()));
            const auto flattened = SaveService::flatten_on_white(image);
            const auto hash = QCryptographicHash::hash(QByteArrayView(reinterpret_cast<const char *>(flattened.constBits()),
                flattened.sizeInBytes()), QCryptographicHash::Sha256).toHex();
            QCOMPARE(QString::fromLatin1(hash), row["sha256"].toString());
        }
    }
    void saveReservationAsyncAndFailureCleanup() {
        QTemporaryDir temp;
        QSettings qs(temp.filePath("save.ini"), QSettings::IniFormat);
        ToolSettingsManager config(qs);
        config.set_screenshot_save_path(temp.path());
        config.set_screenshot_save_path("relative-path");
        QCOMPARE(config.get_screenshot_save_path(), temp.path());
        SaveService service(config);
        const auto stem = temp.filePath("collision");
        QCOMPARE(SaveService::claim_first_free(stem, ".png"), stem + ".png");
        QCOMPARE(SaveService::claim_first_free(stem, ".png"), stem + "_1.png");
        QCOMPARE(SaveService::claim_first_free(stem, ".png"), stem + "_2.png");
        QImage image(24, 16, QImage::Format_ARGB32);
        image.fill(Qt::red);
        const auto result = service.save_qimage(image, temp.path(), "prefix", "suffix", "PNG", {});
        QVERIFY(result.first);
        QVERIFY(result.second);
        QCOMPARE(QImage(*result.second).pixelColor(10, 10), QColor(Qt::red));
        const auto original = SaveService::save_beside(image, *result.second, "original", {});
        QVERIFY(original);
        QVERIFY(original->endsWith("_original.png"));
        const auto placeholder = SaveService::claim_first_free(temp.filePath("bad"), ".bad");
        QVERIFY(!SaveService::save_reserved_image(image, placeholder, "INVALID", {}));
        QVERIFY(!QFile::exists(placeholder));
        QFile keep(temp.filePath("nonempty.bad"));
        QVERIFY(keep.open(QIODevice::WriteOnly));
        keep.write("do-not-delete");
        keep.close();
        SaveService::cleanup_failed_placeholder(keep.fileName());
        QVERIFY(QFile::exists(keep.fileName()));
        QVERIFY(!service.save_qimage(QImage(), {}, {}, {}, "PNG", {}).second);
        // An unwritable save folder fails like any other save instead of throwing out of the
        // confirm handler, where nothing above catches.
        QFile blocker(temp.filePath("not-a-folder"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));
        blocker.close();
        const auto unwritable = blocker.fileName() + "/sub";
        const auto failed = service.save_qimage(image, unwritable, "prefix", {}, "PNG", {});
        QVERIFY(!failed.first);
        QVERIFY(!failed.second);
        QVERIFY(!service.save_qimage_async(image, unwritable, "prefix", {}, "PNG", {}));
        // The side copy of an already saved file never takes the caller down with it.
        QVERIFY(!SaveService::save_beside(image, temp.filePath("missing-dir/original.png"), "original", {}));
        QSemaphore ready;
        bool success = false;
        QString callbackPath;
        const auto asyncPath = service.save_qimage_async(image, temp.path(), "async", {}, "PNG", SaveOptions{},
            [&](bool value, const QString &path) { success = value; callbackPath = path; ready.release(); });
        QVERIFY(asyncPath);
        QVERIFY(ready.tryAcquire(1, 5000));
        QVERIFY(success);
        QCOMPARE(callbackPath, *asyncPath);
        QCOMPARE(QImage(*asyncPath).size(), image.size());
        const auto pdf = temp.filePath("capture.pdf");
        QVERIFY(SaveService::save_qimage_to_path(image, pdf, "PDF", SaveOptions{}));
        QFile pdfFile(pdf);
        QVERIFY(pdfFile.open(QIODevice::ReadOnly));
        QVERIFY(pdfFile.readAll().startsWith("%PDF-"));
        QThreadPool::globalInstance()->waitForDone();
    }
    void offeredFormatsSaveAndImportedFormatsDecode() {
        // The formats the save dialogs and settings offer, and the suffixes the clipboard image form accepts.
        QTemporaryDir temp;
        QImage image(24, 16, QImage::Format_ARGB32);
        image.fill(QColor(30, 120, 200));
        for (const char *format : {"PNG", "JPG", "BMP", "WEBP"}) {
            const auto path = temp.filePath(QString("shot.%1").arg(QString(format).toLower()));
            QVERIFY2(SaveService::save_qimage_to_path(image, path, format, {}), format);
            QCOMPARE(QImage(path).size(), image.size());
        }
        const auto readable = QImageReader::supportedImageFormats();
        for (const char *suffix : {"png", "jpg", "jpeg", "bmp", "gif", "webp", "tif", "tiff", "ico"})
            QVERIFY2(readable.contains(suffix), suffix);
    }
    void toolbarSerializationAndResetSignalOrder() {
        QTemporaryDir temp;
        QSettings qs(temp.filePath("ordering.ini"), QSettings::IniFormat);
        ToolSettingsManager config(qs);
        const auto expected = toolbar_layout::default_layout();
        QCOMPARE(toolbar_layout::save_layout(config, QJsonArray()), expected);
        auto serialization = QJsonDocument(expected).toJson(QJsonDocument::Compact);
        serialization.replace(",", ", ");
        QCOMPARE(config.get_app_setting(toolbar_layout::SETTING_KEY).toString(), QString::fromUtf8(serialization));
        QCOMPARE(toolbar_layout::load_layout(config), expected);
        config.set_app_setting(toolbar_layout::SETTING_KEY, "{not-json");
        QCOMPARE(toolbar_layout::load_layout(config), expected);
        QStringList order;
        connect(&config, &ToolSettingsManager::settings_changed, this, [&](const QString &tool, const QVariantMap &) { order.append(tool); });
        config.reset_all();
        QCOMPARE(order, QStringList({"pen", "highlighter", "mosaic", "spotlight", "watermark", "rect", "ellipse", "arrow", "text", "number", "eraser"}));
    }
};
QTEST_MAIN(ParityTests)
#include "test_parity.moc"
