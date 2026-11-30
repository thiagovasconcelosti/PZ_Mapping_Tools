#ifndef WORLDEDBRIDGEEXPORTS_H
#define WORLDEDBRIDGEEXPORTS_H

// Entry points into file writers that live in mainwindow.cpp, so the
// pzbridge server can run them with explicit paths and no dialogs.

#include <QString>
#include <QStringList>

class World;
enum class InGameMapFeatureScope;

namespace WorldEdBridgeExports {

// worldmap.xml + worldmap.xml.bin, written atomically (both or neither).
bool writeInGameMapFiles(World *world, const QString &xmlFileName,
                         InGameMapFeatureScope scope, QString *error);

// worldmap-forest.xml(.bin), forest.png and forest.pyramid.zip in a folder.
bool writeInGameMapForest(World *world, const QString &outputDirectory,
                          QStringList *writtenFiles, QString *error);

} // namespace WorldEdBridgeExports

#endif // WORLDEDBRIDGEEXPORTS_H
