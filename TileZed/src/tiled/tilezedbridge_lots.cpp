#include "tilezedbridge_lots.h"

#include "pzbridgeserver.h"

#include "addremovemapobject.h"
#include "documentmanager.h"
#include "mapdocument.h"
#include "mapmanager.h"
#include "painttilelayer.h"
#include "tilesetmanager.h"

#include "layer.h"
#include "map.h"
#include "maplevel.h"
#include "mapobject.h"
#include "objectgroup.h"
#include "tilelayer.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QUndoStack>

using namespace Tiled;
using namespace Tiled::Internal;
using namespace PzBridge;

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

QJsonObject T(const char *type, const char *description = nullptr)
{
    return schemaType(type, description ? L(description) : QString());
}

QJsonObject props(std::initializer_list<std::pair<const char *, QJsonObject>> list)
{
    QJsonObject o;
    for (const auto &p : list)
        o.insert(L(p.first), p.second);
    return o;
}

QStringList req(std::initializer_list<const char *> list)
{
    QStringList r;
    for (const char *s : list)
        r << L(s);
    return r;
}

MapDocument *requireDoc()
{
    MapDocument *doc = DocumentManager::instance()->currentDocument();
    if (!doc)
        throw Error(NoDocument, QStringLiteral("No map is open in TileZed"));
    return doc;
}

QString luaQuote(const QString &s)
{
    QString out = s;
    out.replace(QLatin1String("\\"), QLatin1String("\\\\")).replace(QLatin1String("\""), QLatin1String("\\\""));
    return QLatin1Char('"') + out + QLatin1Char('"');
}

QString lotPathParam(const QJsonObject &p)
{
    QString path;
    for (const char *key : {"path", "tbx", "tmx"}) {
        if (p.contains(L(key))) {
            path = stringParam(p, key);
            break;
        }
    }
    if (path.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Pass path (or tbx / tmx): the .tbx or .tmx to place"));
    const QString canonical = MapManager::instance()->pathForMap(QFileInfo(path).absoluteFilePath(), QString());
    if (canonical.isEmpty())
        throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(path)));
    return canonical;
}

MapInfo *loadFresh(const QString &path)
{
    MapManager *mgr = MapManager::instance();
    MapInfo *cached = mgr->mapInfo(path);
    if (cached && cached->map() && !cached->isLoading()) {
        QMetaObject::invokeMethod(mgr, "fileChanged", Qt::DirectConnection, Q_ARG(QString, path));
        QMetaObject::invokeMethod(mgr, "fileChangedTimeout", Qt::DirectConnection);
        QElapsedTimer timer;
        timer.start();
        while (cached->isLoading() && timer.elapsed() < 60000)
            QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    }
    MapInfo *info = mgr->loadMap(path, QString(), false);
    if (!info || !info->map())
        throw Error(InternalError, QStringLiteral("Could not load %1: %2")
                    .arg(QDir::toNativeSeparators(path), mgr->errorString()));
    return info;
}

ObjectGroup *objectGroupNamed(Map *map, const QString &name)
{
    const int index = map->indexOfLayer(name, Layer::ObjectGroupType);
    return index >= 0 ? map->layerAt(index)->asObjectGroup() : nullptr;
}

TileLayer *tileLayerNamed(Map *map, const QString &name)
{
    const int index = map->indexOfLayer(name, Layer::TileLayerType);
    return index >= 0 ? map->layerAt(index)->asTileLayer() : nullptr;
}

void ensureLayers(Server *server, MapDocument *doc, const QStringList &tileLayers, const QStringList &objectLayers)
{
    QString code;
    for (const QString &name : tileLayers)
        if (!tileLayerNamed(doc->map(), name))
            code += QStringLiteral("if layerNamed(%1) == nil then map:addLayer(map:newTileLayer(%1)) end\n").arg(luaQuote(name));
    for (const QString &name : objectLayers)
        if (!objectGroupNamed(doc->map(), name))
            code += QStringLiteral("if layerNamed(%1) == nil then map:addLayer(map:newObjectLayer(%1)) end\n").arg(luaQuote(name));
    if (code.isEmpty())
        return;
    QJsonObject params;
    params.insert(L("code"), code);
    server->call(L("lua.exec"), params);
}

QJsonObject lotInfo(ObjectGroup *og, MapObject *o)
{
    QJsonObject j;
    j.insert(L("layer"), og->nameWithPrefix());
    j.insert(L("index"), og->objects().indexOf(o));
    j.insert(L("path"), QDir::toNativeSeparators(o->type()));
    j.insert(L("x"), int(o->x()));
    j.insert(L("y"), int(o->y()));
    j.insert(L("w"), int(o->width()));
    j.insert(L("h"), int(o->height()));
    j.insert(L("level"), og->level());
    return j;
}

QJsonObject mergeMap(Server *server, MapDocument *doc, MapInfo *info, int x, int y, int level)
{
    Map *original = info->map();
    Map *source = MapManager::instance()->convertOrientation(original, doc->map()->orientation());
    if (source == original) {
        source = original->clone();
        TilesetManager::instance()->addReferences(source->tilesets());
    }

    QStringList tileLayers, objectLayers;
    for (Layer *layer : source->layers()) {
        const QString name = QStringLiteral("%1_%2").arg(layer->level() + level).arg(MapLevel::layerNameWithoutPrefix(layer->name()));
        if (TileLayer *tl = layer->asTileLayer()) {
            if (!tl->isEmpty())
                tileLayers << name;
        } else if (ObjectGroup *og = layer->asObjectGroup()) {
            if (!og->objects().isEmpty())
                objectLayers << name;
        }
    }

    QJsonObject r;
    try {
        doc->unifyTilesets(source);
        ensureLayers(server, doc, tileLayers, objectLayers);

        const QRect mapRect(0, 0, doc->map()->width(), doc->map()->height());
        QJsonArray painted;
        int objects = 0;
        for (Layer *layer : source->layers()) {
            const QString name = QStringLiteral("%1_%2").arg(layer->level() + level).arg(MapLevel::layerNameWithoutPrefix(layer->name()));
            if (TileLayer *tl = layer->asTileLayer()) {
                if (tl->isEmpty())
                    continue;
                TileLayer *target = tileLayerNamed(doc->map(), name);
                const QRect area = QRect(x, y, tl->width(), tl->height()) & mapRect;
                if (!target || area.isEmpty())
                    continue;
                TileLayer *part = tl->copy(area.translated(-x, -y));
                doc->undoStack()->push(new PaintTileLayer(doc, target, area.x(), area.y(), part, QRegion(area), false));
                delete part;
                painted.append(name);
            } else if (ObjectGroup *og = layer->asObjectGroup()) {
                ObjectGroup *target = objectGroupNamed(doc->map(), name);
                if (!target)
                    continue;
                for (MapObject *o : og->objects()) {
                    MapObject *copy = o->clone();
                    copy->setPosition(o->position() + QPointF(x, y));
                    doc->undoStack()->push(new AddMapObject(doc, target, copy));
                    ++objects;
                }
            }
        }
        r.insert(L("layers"), painted);
        r.insert(L("objects"), objects);
    } catch (...) {
        TilesetManager::instance()->removeReferences(source->tilesets());
        delete source;
        throw;
    }
    TilesetManager::instance()->removeReferences(source->tilesets());
    delete source;
    return r;
}

} // namespace

namespace Tiled {
namespace Internal {

void registerLotMethods(Server *server)
{
    server->addMethod(L("lot.add"), L("Place a .tbx or .tmx in the active map at x,y. mode lot (default): a lot object in <level>_Lots. "
                                      "mode merge: copy its tiles and objects into the map's layers (creates missing layers)."), true,
                      schemaObject(props({{"path", T("string", ".tbx or .tmx file")},
                                          {"tbx", T("string", "Same as path")}, {"tmx", T("string", "Same as path")},
                                          {"x", T("integer")}, {"y", T("integer")},
                                          {"level", T("integer", "Default 0")},
                                          {"mode", T("string", "lot or merge")}}), req({"x", "y"})),
                      [server](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString path = lotPathParam(p);
        const int x = intParam(p, "x"), y = intParam(p, "y");
        const int level = intParam(p, "level", 0);
        const QString mode = stringParam(p, "mode", L("lot"));
        if (mode != QLatin1String("lot") && mode != QLatin1String("merge"))
            throw Error(InvalidParams, QStringLiteral("mode must be lot or merge"));
        MapInfo *info = loadFresh(path);
        const QRect area(QPoint(x, y), info->size());
        if (!QRect(0, 0, doc->map()->width(), doc->map()->height()).intersects(area))
            throw Error(OutOfBounds, QStringLiteral("Lot %1x%2 at %3,%4 is outside the map (%5x%6)")
                        .arg(area.width()).arg(area.height()).arg(x).arg(y)
                        .arg(doc->map()->width()).arg(doc->map()->height()));

        QJsonObject r;
        r.insert(L("mode"), mode);
        r.insert(L("path"), QDir::toNativeSeparators(path));
        r.insert(L("x"), x);
        r.insert(L("y"), y);
        r.insert(L("level"), level);
        r.insert(L("w"), area.width());
        r.insert(L("h"), area.height());
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }

        if (mode == QLatin1String("lot")) {
            const QString layerName = QStringLiteral("%1_Lots").arg(level);
            ensureLayers(server, doc, QStringList(), QStringList() << layerName);
            ObjectGroup *og = objectGroupNamed(doc->map(), layerName);
            if (!og)
                throw Error(InternalError, QStringLiteral("Could not create layer %1").arg(layerName));
            MapObject *o = new MapObject(L("lot"), path, QPointF(x, y), QSizeF(area.size()));
            doc->undoStack()->push(new AddMapObject(doc, og, o));
            r.insert(L("layer"), layerName);
            r.insert(L("index"), og->objects().indexOf(o));
            return r;
        }

        const QJsonObject merged = mergeMap(server, doc, info, x, y, level);
        for (auto it = merged.begin(); it != merged.end(); ++it)
            r.insert(it.key(), it.value());
        return r;
    });

    server->addMethod(L("lot.list"), L("Lot objects in the active map (all <level>_Lots style object layers)."), false,
                      schemaObject(props({{"level", T("integer", "Only this level")}})),
                      [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const bool oneLevel = p.contains(L("level"));
        const int level = intParam(p, "level", 0);
        QJsonArray list;
        for (Layer *layer : doc->map()->layers()) {
            ObjectGroup *og = layer->asObjectGroup();
            if (!og || (oneLevel && og->level() != level))
                continue;
            for (MapObject *o : og->objects())
                if (o->name() == QLatin1String("lot") && !o->type().isEmpty())
                    list.append(lotInfo(og, o));
        }
        QJsonObject r;
        r.insert(L("lots"), list);
        return r;
    });
}

} // namespace Internal
} // namespace Tiled
