#ifndef TILEZEDGROUND_H
#define TILEZEDGROUND_H

namespace PzBridge {
class Server;
}

namespace Tiled {
namespace Internal {

void registerGroundMethods(PzBridge::Server *s);

} // namespace Internal
} // namespace Tiled

#endif // TILEZEDGROUND_H
