#ifndef TILESRELOADBRIDGE_H
#define TILESRELOADBRIDGE_H

// tiles.reload: read the Tiles folders and tile properties again without
// restarting the editor (new sheets, changed sheets, .tiles files).

#include "pzbridgeserver.h"

class QMainWindow;

namespace PzBridge {
void registerTilesReloadMethods(Server *s);
// Adds "Reload Tiles" to the window's Tools menu (or a new menu if absent).
void addTilesReloadAction(QMainWindow *window);
// Runs the reload and returns the same JSON as the API method.
QJsonObject reloadTiles(bool all, const QStringList &names);
}

#endif // TILESRELOADBRIDGE_H
