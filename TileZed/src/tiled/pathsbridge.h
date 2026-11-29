#ifndef PATHSBRIDGE_H
#define PATHSBRIDGE_H

// Shared-path methods (Tiles / config catalogs / game folder) for any
// pzbridge server, so first-run setup never needs a person at the dialog:
// app.paths, app.setPaths, app.restart.

#include "pzbridgeserver.h"

namespace PzBridge {
void registerPathMethods(Server *s);
}

#endif // PATHSBRIDGE_H
