#ifndef TILEZEDBRIDGE_LOTS_H
#define TILEZEDBRIDGE_LOTS_H

namespace PzBridge {
class Server;
}

namespace Tiled {
namespace Internal {

void registerLotMethods(PzBridge::Server *server);

} // namespace Internal
} // namespace Tiled

#endif // TILEZEDBRIDGE_LOTS_H
