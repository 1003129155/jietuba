// Development-only: plays the README's demonstrations with the program's real windows on the offscreen platform and
// writes their frames (see make.py). Settings and data are the test sandbox's.
#include "scenes.h"
#include "core/i18n.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "ocr/ocr_manager.h"
#include "ocr/ppocr_models.h"
#include "pin/pin_manager.h"
#include "settings/tool_settings.h"
#include "ui/motion.h"
#include "video/camera_worker.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QFile>
#include <QFontDatabase>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>

namespace jietuba::demo {
QImage SceneContext::picture(const QString &name) const {
    const QImage image(pictures.filePath(name + ".png"));
    if (image.isNull()) qFatal("demo: no picture %s", qPrintable(name));
    return image.convertToFormat(QImage::Format_ARGB32);
}

const QHash<QString, Scene> &scenes() {
    static const QHash<QString, Scene> all{{"annotate", annotate_scene}, {"clipboard", clipboard_scene}, {"pins", pins_scene}, {"collage", collage_scene},
                                            {"ocr", ocr_scene}, {"scan", scan_scene}, {"formula", formula_scene},
                                            {"translate", translate_scene}, {"draw", draw_scene}, {"shortcuts", shortcuts_scene},
                                            {"scroll", scroll_scene}, {"record", record_scene}};
    return all;
}
}

using namespace jietuba;

int main(int argc, char **argv) {
    // The camera is read in a process of its own, which the program starts from its own file.
    if (argc > 1 && std::string(argv[1]) == "--camera-worker") return video::camera_main({argv + 2, argv + argc});
    QApplication application(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    QCommandLineParser parser;
    const QCommandLineOption language("language", "", "code", "en"), pictures("pictures", "", "folder"), output("output", "", "folder"),
        scale("scale", "", "percent", "125"), models("models", "", "folder"), translator("translator", "", "address");
    parser.addOptions({language, pictures, output, scale, models, translator});
    parser.addPositionalArgument("scene", "");
    parser.process(application);
    const auto scene = demo::scenes().value(parser.positionalArguments().value(0));
    if (!scene || !QDir().mkpath(parser.value(output))) return 2;

    // The program runs without a console.
    static QFile log(QDir(parser.value(output)).filePath("log.txt"));
    if (log.open(QIODevice::WriteOnly))
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &message) {
            if (type == QtDebugMsg || message.startsWith("This plugin does not support")) return;
            log.write(message.toUtf8() + '\n');
            log.flush();
        });

    QFont font(QStringList{"Segoe UI", "Microsoft YaHei"}, 9);
    QApplication::setFont(font);
    // The offscreen platform reads no .ttc files by itself, and without them Microsoft YaHei turns into another face.
    const QDir fonts(qEnvironmentVariable("QT_QPA_FONTDIR"));
    for (const auto &file : fonts.entryList({"msyh*.ttc", "msjh*.ttc", "YuGoth*.ttc", "simsun.ttc"}, QDir::Files)) QFontDatabase::addApplicationFont(fonts.filePath(file));
    QFont::insertSubstitution("Segoe UI Variable Text", "Segoe UI");
    QTemporaryDir folder;
    QSettings settings(folder.filePath("demo.ini"), QSettings::IniFormat);
    auto *config = get_tool_settings_manager(&settings);
    config->set_ui_theme_mode("light");
    config->set_language(parser.value(language));
    config->set_app_setting("ui_scale_percent", parser.value(scale).toInt());
    config->set_app_setting("dialog_scale_percent", parser.value(scale).toInt());
    get_ui_theme()->init(config, &application);
    motion::install_popup_fade(application);
    I18nManager::load_language(parser.value(language));
    get_theme().init(config);
    get_ui_scale().init(config);
    get_dialog_scale().init(config);
    if (parser.isSet(models)) ppocr_models::set_models_root_for_test(parser.value(models));
    config->set_ocr_engine(OCRManager::ENGINE_PP_RUST);

    const bool written = scene({config, QDir(parser.value(pictures)), parser.value(output), parser.value(translator)});
    PinManager::instance()->close_all();
    return written ? 0 : 1;
}
