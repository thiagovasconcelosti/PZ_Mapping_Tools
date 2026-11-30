#ifndef WORLDEDPATHSBRIDGE_H
#define WORLDEDPATHSBRIDGE_H

// Shared-path methods for the WorldEd pzbridge server (app.paths,
// app.setPaths, app.restart), so first-run setup never needs a person at
// the dialog. windows.h (pulled in by portablesettings.h) stays in the .cpp.

#include "pzbridgeserver.h"

#include <QStringList>

#include <functional>

namespace PzBridge {
// reopenArguments: files to pass to the restarted editor (the open worlds).
void registerWorldEdPathMethods(Server *s, std::function<QStringList()> reopenArguments);
}

#endif // WORLDEDPATHSBRIDGE_H
