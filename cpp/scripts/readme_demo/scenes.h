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
    QImage picture(const QString &name) const;
};

// Each scene builds its own stage and returns whether its frames were written.
using Scene = std::function<bool(const SceneContext &)>;
const QHash<QString, Scene> &scenes();

bool annotate_scene(const SceneContext &context);
}
