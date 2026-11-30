#ifndef TILEZEDLIVE_H
#define TILEZEDLIVE_H

namespace PzBridge {
class Server;
}

namespace Tiled {
namespace Internal {

// view.get, view.highlight and the flash over the area each call changed.
void registerLiveMethods(PzBridge::Server *server);

} // namespace Internal
} // namespace Tiled

#endif // TILEZEDLIVE_H
