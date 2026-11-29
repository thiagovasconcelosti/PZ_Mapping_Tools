#ifndef BUILDINGEDBRIDGE_H
#define BUILDINGEDBRIDGE_H

namespace PzBridge {
class Server;
}

namespace BuildingEditor {

class BuildingEditorWindow;

// Starts the pzbridge server for BuildingEd and registers its methods.
PzBridge::Server *startBuildingEdBridge(BuildingEditorWindow *window);

} // namespace BuildingEditor

#endif // BUILDINGEDBRIDGE_H
