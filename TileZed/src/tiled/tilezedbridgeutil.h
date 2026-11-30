#ifndef TILEZEDBRIDGEUTIL_H
#define TILEZEDBRIDGEUTIL_H

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>

#include <initializer_list>
#include <utility>

namespace Tiled {
namespace Internal {
class MapDocument;
}
}

namespace PzBridge {
namespace TileZedUtil {

QString L(const char *s);

Tiled::Internal::MapDocument *requireDoc();

QString luaQuote(const QString &s);

struct LuaRun
{
    QStringList output;
    QJsonValue result;
};

LuaRun runLua(Tiled::Internal::MapDocument *doc, const QString &code, bool apply, const QString &undoText);

QJsonObject props(std::initializer_list<std::pair<const char *, QJsonObject>> list);
QStringList req(std::initializer_list<const char *> list);
QJsonObject T(const char *type, const char *description = nullptr);

void checkRect(Tiled::Internal::MapDocument *doc, int x, int y, int w, int h);
QJsonValue dryRunResult(const QString &what);
void followEdit(Tiled::Internal::MapDocument *doc, int x, int y);

} // namespace TileZedUtil
} // namespace PzBridge

#endif // TILEZEDBRIDGEUTIL_H
