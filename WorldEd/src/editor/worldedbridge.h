#ifndef WORLDEDBRIDGE_H
#define WORLDEDBRIDGE_H

namespace PzBridge {
class Server;
}

class MainWindow;

// Starts the pzbridge server for WorldEd (port 47803) and registers its methods.
PzBridge::Server *startWorldEdBridge(MainWindow *window);

#endif // WORLDEDBRIDGE_H
