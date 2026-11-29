#ifndef TILEZEDBRIDGE_H
#define TILEZEDBRIDGE_H

namespace PzBridge {
class Server;
}

namespace Tiled {
namespace Internal {

class MainWindow;

// Starts the pzbridge server for TileZed and registers its methods.
PzBridge::Server *startTileZedBridge(MainWindow *window);

} // namespace Internal
} // namespace Tiled

#endif // TILEZEDBRIDGE_H
