#pragma once
#include <QDir>
#include <QHash>
#include <QString>
#include <functional>

namespace jietuba {
class ToolSettingsManager;
}

namespace jietuba::demo {
class Stage;

struct SceneContext {
    ToolSettingsManager *config;
    // Pictures of the pages, by page name.
    QDir pictures;
    QString output;
    // A stand-in for a translation service, at this address.
    QString translator;
    QImage picture(const QString &name) const;
};

// Each scene builds its own stage and returns whether its frames were written.
using Scene = std::function<bool(const SceneContext &)>;
const QHash<QString, Scene> &scenes();

bool annotate_scene(const SceneContext &context);
bool clipboard_scene(const SceneContext &context);
bool pins_scene(const SceneContext &context);
bool collage_scene(const SceneContext &context);
bool ocr_scene(const SceneContext &context);
bool scan_scene(const SceneContext &context);
bool formula_scene(const SceneContext &context);
bool translate_scene(const SceneContext &context);
bool draw_scene(const SceneContext &context);
bool shortcuts_scene(const SceneContext &context);
bool scroll_scene(const SceneContext &context);
bool record_scene(const SceneContext &context);
}
