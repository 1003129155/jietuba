#pragma once
#include <QDir>
#include <QString>

// The offscreen platform may have no font directory, so tests load font files by path.
inline QString system_font_file(const char *windows_name) {
#ifdef Q_OS_WIN
    return QDir(qEnvironmentVariable("WINDIR")).filePath(QString("Fonts/") + windows_name);
#else
    const QString name(windows_name);
    if (name == "arial.ttf") return "/System/Library/Fonts/Supplemental/Arial.ttf";
    if (name == "consola.ttf") return "/System/Library/Fonts/Supplemental/Andale Mono.ttf";
    return "/System/Library/Fonts/Hiragino Sans GB.ttc";
#endif
}
