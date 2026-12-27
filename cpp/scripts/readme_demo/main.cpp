// Development-only: plays the README's demonstrations with the program's real windows on the offscreen platform and
// writes their frames (see make.py). Settings and data are the test sandbox's.
#include "scenes.h"
#include "core/i18n.h"
#include "core/theme.h"
#include "core/ui_scale.h"
#include "core/ui_theme.h"
#include "pin/pin_manager.h"
#include "settings/tool_settings.h"
#include "ui/motion.h"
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
    static const QHash<QString, Scene> all{{"annotate", annotate_scene}};
    return all;
}
}

using namespace jietuba;

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    QCommandLineParser parser;
    const QCommandLineOption language("language", "", "code", "en"), pictures("pictures", "", "folder"), output("output", "", "folder"),
        scale("scale", "", "percent", "125");
    parser.addOptions({language, pictures, output, scale});
    parser.addPositionalArgument("scene", "");
    parser.process(application);
    const auto scene = demo::scenes().value(parser.positionalArguments().value(0));
    if (!scene || !QDir().mkpath(parser.value(output))) return 2;

    // The program runs without a console.
    static QFile log(QDir(parser.value(output)).filePath("log.txt"));
    if (log.open(QIODevice::WriteOnly))
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &message) {
            if (type == QtDebugMsg) return;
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

    const bool written = scene({config, QDir(parser.value(pictures)), parser.value(output)});
    PinManager::instance()->close_all();
    return written ? 0 : 1;
}
