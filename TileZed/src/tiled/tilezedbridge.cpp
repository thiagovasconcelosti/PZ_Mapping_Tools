#include "tilezedbridge.h"

#include "pzbridgedock.h"
#include "pzbridgeserver.h"
#include "pathsbridge.h"
#include "tilesreloadbridge.h"
#include "tilezedbridgeutil.h"
#include "tilezeddata.h"
#include "tilezedground.h"
#include "tilezedlive.h"

#include "changetileselection.h"
#include "documentmanager.h"
#include "luatiled.h"
#include "mainwindow.h"
#include "mapdocument.h"
#include "mapview.h"
#include "zoomable.h"
#include "worlded/world.h"
#include "worlded/worldcell.h"
#include "worlded/worldedmgr.h"

#include "BuildingEditor/buildingtiles.h"

#include "layer.h"
#include "map.h"
#include "maplevel.h"
#include "objectgroup.h"
#include "tilelayer.h"

#include "../portablesettings.h"

#include <QApplication>
#include <QColor>
#include <QVector>
#include <climits>
#include <QDir>
#include <QHash>
#include <QImage>
#include <QMap>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QScrollBar>
#include <QTimer>

extern "C" {
#include "lua.h"
}

using namespace Tiled;
using namespace Tiled::Internal;
using namespace PzBridge;

namespace PzBridge {
namespace TileZedUtil {

QString L(const char *s) { return QString::fromLatin1(s); }

MainWindow *gWindow = nullptr;

DocumentManager *docs() { return DocumentManager::instance(); }

MapDocument *requireDoc()
{
    MapDocument *doc = docs()->currentDocument();
    if (!doc)
        throw Error(NoDocument, QStringLiteral("No map is open in TileZed"));
    return doc;
}

QString luaQuote(const QString &s)
{
    QString out;
    out.reserve(s.size() + 2);
    out += QLatin1Char('"');
    for (const QChar c : s) {
        switch (c.unicode()) {
        case '\\': out += QLatin1String("\\\\"); break;
        case '"': out += QLatin1String("\\\""); break;
        case '\n': out += QLatin1String("\\n"); break;
        case '\r': out += QLatin1String("\\r"); break;
        default: out += c; break;
        }
    }
    out += QLatin1Char('"');
    return out;
}

static const char *Prelude =
        "__pzb_out = {}\n"
        "__pzb_result = nil\n"
        "print = function(...)\n"
        "  local t = {}\n"
        "  for i = 1, select('#', ...) do t[#t + 1] = tostring(select(i, ...)) end\n"
        "  __pzb_out[#__pzb_out + 1] = table.concat(t, '\\t')\n"
        "end\n"
        "function result(v) __pzb_result = v end\n"
        "function layerNamed(name)\n"
        "  for i = 0, map:layerCount() - 1 do\n"
        "    local l = map:layerAt(i)\n"
        "    if l:nameWithPrefix() == name or l:name() == name then return l end\n"
        "  end\n"
        "  return nil\n"
        "end\n"
        "function tileLayerNamed(name)\n"
        "  local l = layerNamed(name)\n"
        "  if l == nil then error('layer not found: ' .. name) end\n"
        "  local t = l:asTileLayer()\n"
        "  if t == nil then error('not a tile layer: ' .. name) end\n"
        "  return t\n"
        "end\n"
        "function setTileChecked(layer, x, y, name)\n"
        "  if not layer:setTileByName(x, y, name) then error('tile not found or out of bounds: ' .. name) end\n"
        "end\n";

LuaRun runLua(MapDocument *doc, const QString &code, bool apply, const QString &undoText)
{
    const QString script = QString::fromUtf8(Prelude) + code + QLatin1Char('\n');

    int cellX = -1, cellY = -1;
    if (WorldCell *cell = WorldEd::WorldEdMgr::instance()->cellForMap(doc->fileName())) {
        const GenerateLotsSettings &settings = cell->world()->getGenerateLotsSettings();
        cellX = settings.worldOrigin.x() + cell->x();
        cellY = settings.worldOrigin.y() + cell->y();
    }
    Lua::LuaScript scripter(doc->map(), cellX, cellY);
    scripter.mMap.mSelection = doc->tileSelection();
    scripter.mMap.mClipToSelection = false;
    QString error;
    const bool ok = scripter.dostring(script, QStringLiteral("pzbridge"), error);

    LuaRun run;
    if (lua_State *state = scripter.L) {
        lua_getglobal(state, "__pzb_out");
        if (lua_istable(state, -1)) {
            const int n = int(lua_rawlen(state, -1));
            for (int i = 1; i <= n; ++i) {
                lua_rawgeti(state, -1, i);
                run.output << QString::fromUtf8(lua_tostring(state, -1));
                lua_pop(state, 1);
            }
        }
        lua_pop(state, 1);
        lua_getglobal(state, "__pzb_result");
        if (lua_isboolean(state, -1))
            run.result = bool(lua_toboolean(state, -1));
        else if (lua_isnumber(state, -1))
            run.result = double(lua_tonumber(state, -1));
        else if (lua_isstring(state, -1))
            run.result = QString::fromUtf8(lua_tostring(state, -1));
        lua_pop(state, 1);
    }
    if (!ok) {
        QJsonObject data;
        data.insert(L("output"), QJsonArray::fromStringList(run.output));
        data.insert(L("error"), error);
        throw Error(ScriptError, error.isEmpty() ? QStringLiteral("Lua script failed") : error, data);
    }
    if (apply) {
        QRegion altered;
        int alteredLevel = -1;
        for (Lua::LuaLayer *ll : scripter.mMap.mLayers) {
            if (Lua::LuaTileLayer *tl = ll->asTileLayer()) {
                if (tl->mOrig && !tl->mAltered.isEmpty()) {
                    altered += tl->mAltered;
                    if (alteredLevel < 0)
                        alteredLevel = tl->mOrig->level();
                }
            }
        }
        gWindow->ApplyScriptChanges(doc, undoText, &scripter.mMap);
        if (!altered.isEmpty())
            noteEdit(altered.boundingRect(), alteredLevel);
    }
    return run;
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

QJsonObject T(const char *type, const char *description)
{
    return schemaType(type, description ? L(description) : QString());
}

void checkRect(MapDocument *doc, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0)
        throw Error(InvalidParams, QStringLiteral("w and h must be positive"));
    const QRect bounds(0, 0, doc->map()->width(), doc->map()->height());
    if (!bounds.contains(QRect(x, y, w, h)))
        throw Error(OutOfBounds, QStringLiteral("Rect %1,%2 %3x%4 is outside the map (%5x%6)")
                    .arg(x).arg(y).arg(w).arg(h).arg(bounds.width()).arg(bounds.height()));
}

QJsonValue dryRunResult(const QString &what)
{
    QJsonObject r;
    r.insert(L("dryRun"), true);
    r.insert(L("would"), what);
    return r;
}

bool gFollowEdits = true;

void centerOn(MapDocument *doc, int x, int y)
{
    if (docs()->currentDocument() != doc)
        return;
    docs()->centerViewOn(x, y);
}

// Keeps the camera on what a remote client just changed, so a person
// watching sees the map being built.
void followEdit(MapDocument *doc, int x, int y)
{
    if (!gFollowEdits)
        return;
    centerOn(doc, x, y);
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
}

QJsonObject regionJson(const QRegion &region)
{
    QJsonObject o;
    QJsonArray rects;
    int count = 0;
    for (const QRect &r : region) {
        QJsonObject j;
        j.insert(L("x"), r.x()); j.insert(L("y"), r.y());
        j.insert(L("w"), r.width()); j.insert(L("h"), r.height());
        rects.append(j);
        count += r.width() * r.height();
    }
    const QRect b = region.boundingRect();
    QJsonObject bounds;
    bounds.insert(L("x"), b.x()); bounds.insert(L("y"), b.y());
    bounds.insert(L("w"), b.width()); bounds.insert(L("h"), b.height());
    o.insert(L("empty"), region.isEmpty());
    o.insert(L("tileCount"), count);
    o.insert(L("bounds"), bounds);
    o.insert(L("rects"), rects);
    return o;
}

QRect gLastEdit;
int gLastEditLevel = -1;

void noteEdit(const QRect &rect, int level)
{
    if (rect.isEmpty())
        return;
    gLastEdit = rect;
    gLastEditLevel = level;
}

QRect lastEditRect()
{
    return gLastEdit;
}

int lastEditLevel()
{
    return gLastEditLevel;
}

} // namespace TileZedUtil
} // namespace PzBridge

namespace {

using namespace PzBridge::TileZedUtil;

QJsonObject docInfo(MapDocument *doc)
{
    QJsonObject o;
    o.insert(L("path"), QDir::toNativeSeparators(doc->fileName()));
    o.insert(L("modified"), !doc->undoStack()->isClean());
    o.insert(L("active"), doc == docs()->currentDocument());
    o.insert(L("width"), doc->map()->width());
    o.insert(L("height"), doc->map()->height());
    o.insert(L("level"), doc->currentLevel());
    return o;
}

QJsonObject ok()
{
    QJsonObject r;
    r.insert(L("ok"), true);
    return r;
}

QHash<QRgb, QStringList> rulesPalette()
{
    QHash<QRgb, QStringList> palette;
    QFile file(QDir(PortableSettings::sharedConfigurationPath()).filePath(QStringLiteral("Rules.txt")));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return palette;
    const QString text = QString::fromUtf8(file.readAll());

    QHash<QString, QStringList> aliases;
    const QRegularExpression aliasRe(QStringLiteral(
        "alias\\s*\\{\\s*name\\s*=\\s*(\\S+)\\s*tiles\\s*=\\s*(\\[[^\\]]*\\]|\\S+)"));
    for (auto it = aliasRe.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        QString list = m.captured(2);
        list.remove(QLatin1Char('[')).remove(QLatin1Char(']'));
        aliases.insert(m.captured(1), list.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts));
    }

    const QRegularExpression ruleRe(QStringLiteral(
        "rule\\s*\\{[^}]*?bitmap\\s*=\\s*0\\s+color\\s*=\\s*(\\d+)\\s+(\\d+)\\s+(\\d+)\\s+tiles\\s*=\\s*(\\[[^\\]]*\\]|\\S+)"));
    for (auto it = ruleRe.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        QString list = m.captured(4);
        list.remove(QLatin1Char('[')).remove(QLatin1Char(']'));
        QStringList tiles;
        for (const QString &t : list.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts)) {
            if (aliases.contains(t))
                tiles += aliases.value(t);
            else if (t.contains(QLatin1Char('_')))
                tiles << t;
        }
        if (!tiles.isEmpty())
            palette.insert(qRgb(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()), tiles);
    }
    return palette;
}

QImage captureView(const QJsonObject &p)
{
    MapDocument *doc = docs()->currentDocument();
    MapView *view = docs()->currentMapView();
    if (!doc || !view)
        return gWindow ? gWindow->grab().toImage() : QImage();
    if (p.value(L("region")).toString() == L("changed"))
        return captureChangedView(p);
    if (p.contains(L("level")))
        doc->setCurrentLevel(p.value(L("level")).toInt());
    if (p.contains(L("x")) && p.contains(L("y"))) {
        const int w = p.value(L("w")).toInt(1), h = p.value(L("h")).toInt(1);
        centerOn(doc, p.value(L("x")).toInt() + w / 2, p.value(L("y")).toInt() + h / 2);
    }
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    return view->viewport()->grab().toImage();
}


void registerMethods(Server *s)
{
    // ---- documents
    s->addMethod(L("doc.list"), L("Open maps."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        for (MapDocument *doc : docs()->documents())
            list.append(docInfo(doc));
        QJsonObject r;
        r.insert(L("docs"), list);
        return r;
    });

    s->addMethod(L("doc.open"), L("Open a .tmx map (or switch to it if already open)."), false,
                 schemaObject(props({{"path", T("string")}}), req({"path"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const QString path = QFileInfo(stringParam(p, "path")).absoluteFilePath();
        if (!QFileInfo::exists(path))
            throw Error(NotFound, QStringLiteral("File not found: %1").arg(path));
        const int index = docs()->findDocument(path);
        if (index >= 0) {
            docs()->switchToDocument(index);
        } else {
            QString dialog;
            bool opened = false;
            runWithoutDialogs([&]() { opened = gWindow->openFile(path); }, &dialog);
            if (!opened || !docs()->currentDocument())
                throw Error(InternalError, dialog.isEmpty() ? QStringLiteral("Could not open %1").arg(path)
                                                       : QStringLiteral("Could not open %1 (%2)").arg(path, dialog));
        }
        return docInfo(docs()->currentDocument());
    });

    QJsonObject layersSchema = T("array", "Layer names with level prefix. Default: the standard TileZed set");
    layersSchema.insert(L("items"), T("string"));
    s->addMethod(L("doc.new"), L("Create a new map (LevelIsometric, 64x32 tiles)."), false,
                 schemaObject(props({{"width", T("integer", "Default 256")},
                                     {"height", T("integer", "Default 256")},
                                     {"path", T("string", "Save here right away")},
                                     {"layers", layersSchema}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const int width = intParam(p, "width", 256);
        const int height = intParam(p, "height", 256);
        if (width < 1 || height < 1 || width > 4096 || height > 4096)
            throw Error(InvalidParams, QStringLiteral("width/height must be 1..4096"));
        QStringList layers;
        bool addLots = false;
        for (const QJsonValue &v : p.value(L("layers")).toArray())
            layers << v.toString();
        if (layers.isEmpty()) {
            // Same set and order WorldEd uses for new cells (MapBaseXML.txt).
            layers = req({"0_Floor", "0_FloorOverlay", "0_FloorOverlay2", "0_FloorOverlay3",
                          "0_FloorOverlay4", "0_FloorOverlay5", "0_FloorOverlay6", "0_Curbs",
                          "0_Walls", "0_Walls2", "0_Furniture", "0_Furniture2", "0_Furniture3",
                          "0_Furniture4", "0_Vegetation"});
            addLots = true;
        }
        Map *map = new Map(Map::LevelIsometric, width, height, 64, 32);
        for (const QString &name : layers) {
            int level = 0;
            MapLevel::levelForLayer(name, &level);
            TileLayer *layer = new TileLayer(MapLevel::layerNameWithoutPrefix(name),
                                             0, 0, width, height);
            layer->setLevel(level);
            map->addLayer(layer);
        }
        if (addLots)
            map->addLayer(new ObjectGroup(QStringLiteral("Lots"), 0, 0, width, height));
        MapDocument *doc = new MapDocument(map);
        gWindow->bridgeAddMapDocument(doc);
        centerOn(doc, width / 2, height / 2);
        const QString path = p.value(L("path")).toString();
        if (!path.isEmpty()) {
            QString error;
            QDir().mkpath(QFileInfo(path).absolutePath());
            if (!doc->save(QFileInfo(path).absoluteFilePath(), &error))
                throw Error(InternalError, error);
        }
        return docInfo(doc);
    });

    s->addMethod(L("doc.save"), L("Save the active map, optionally to a new path."), false,
                 schemaObject(props({{"path", T("string")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QString path = p.value(L("path")).toString();
        if (path.isEmpty())
            path = doc->fileName();
        if (path.isEmpty())
            throw Error(InvalidParams, QStringLiteral("This map has no file yet; pass path"));
        path = QFileInfo(path).absoluteFilePath();
        QString error;
        if (!doc->save(path, &error))
            throw Error(InternalError, error);
        QJsonObject r;
        r.insert(L("path"), QDir::toNativeSeparators(path));
        return r;
    });

    s->addMethod(L("doc.activate"), L("Switch to an open map."), false,
                 schemaObject(props({{"path", T("string")}}), req({"path"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const int index = docs()->findDocument(QFileInfo(stringParam(p, "path")).absoluteFilePath());
        if (index < 0)
            throw Error(NotFound, QStringLiteral("That map is not open"));
        docs()->switchToDocument(index);
        return docInfo(docs()->currentDocument());
    });

    s->addMethod(L("doc.close"), L("Close the active map. Refuses unsaved changes unless force."), false,
                 schemaObject(props({{"force", T("boolean")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        if (!doc->undoStack()->isClean() && !boolParam(p, "force", false))
            throw Error(Busy, QStringLiteral("Unsaved changes; save first or pass force"));
        docs()->closeCurrentDocument();
        return ok();
    });

    // ---- view
    s->addMethod(L("view.center"), L("Center the view on a tile."), false,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"level", T("integer")}}), req({"x", "y"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        if (p.contains(L("level")))
            doc->setCurrentLevel(intParam(p, "level"));
        centerOn(doc, intParam(p, "x"), intParam(p, "y"));
        return ok();
    });
    // ---- selection (what the person selected with the Select tool)
    s->addMethod(L("selection.get"), L("Tile selection in the active map: rects, bounds, tile count. With tiles=true also lists the tiles in it (max 4096 cells)."), false,
                 schemaObject(props({{"tiles", T("boolean", "Include the tiles inside the selection")},
                                     {"layer", T("string", "Only this layer (with tiles=true)")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRegion region = doc->tileSelection();
        QJsonObject r = regionJson(region);
        r.insert(L("level"), doc->currentLevel());
        if (!boolParam(p, "tiles", false))
            return r;
        if (r.value(L("tileCount")).toInt() > 4096)
            throw Error(InvalidParams, QStringLiteral("Selection has more than 4096 tiles; ask for a smaller one"));
        const QString only = p.value(L("layer")).toString();
        QJsonArray cells;
        for (const QRect &rect : region) {
            for (int y = rect.top(); y <= rect.bottom(); ++y) {
                for (int x = rect.left(); x <= rect.right(); ++x) {
                    QJsonObject cell;
                    for (Layer *layer : doc->map()->layers()) {
                        TileLayer *tl = layer->asTileLayer();
                        if (!tl || (!only.isEmpty() && layer->name() != only && layer->nameWithPrefix() != only))
                            continue;
                        const QPoint local(x - tl->x(), y - tl->y());
                        if (!tl->contains(local))
                            continue;
                        const Cell &c = tl->cellAt(local);
                        if (c.isEmpty())
                            continue;
                        cell.insert(layer->nameWithPrefix(), BuildingEditor::BuildingTilesMgr::nameForTile(c.tile));
                    }
                    if (cell.isEmpty())
                        continue;
                    QJsonObject entry;
                    entry.insert(L("x"), x); entry.insert(L("y"), y);
                    entry.insert(L("layers"), cell);
                    cells.append(entry);
                }
            }
        }
        r.insert(L("tiles"), cells);
        return r;
    });

    QJsonObject rectItem = T("object", "{x, y, w, h}");
    QJsonObject rectList = T("array", "Rectangles; empty list clears");
    rectList.insert(L("items"), rectItem);
    s->addMethod(L("selection.set"), L("Set the tile selection (shows on screen, undoable)."), true,
                 schemaObject(props({{"rects", rectList}}), req({"rects"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QRegion region;
        for (const QJsonValue &v : p.value(L("rects")).toArray()) {
            const QJsonObject o = v.toObject();
            const QRect r(o.value(L("x")).toInt(), o.value(L("y")).toInt(),
                          o.value(L("w")).toInt(1), o.value(L("h")).toInt(1));
            checkRect(doc, r.x(), r.y(), r.width(), r.height());
            region += r;
        }
        if (!ctx.dryRun)
            doc->undoStack()->push(new ChangeTileSelection(doc, region));
        return regionJson(region);
    });

    s->addMethod(L("view.follow"), L("Camera follows each edit (default on). Returns the current setting."), false,
                 schemaObject(props({{"enabled", T("boolean", "Omit to just read")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        if (p.contains(L("enabled")))
            gFollowEdits = p.value(L("enabled")).toBool();
        QJsonObject r;
        r.insert(L("enabled"), gFollowEdits);
        return r;
    });
    s->addMethod(L("view.zoom"), L("Set the zoom scale (1 = 100%)."), false,
                 schemaObject(props({{"scale", T("number")}}), req({"scale"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        requireDoc();
        MapView *view = docs()->currentMapView();
        const double scale = p.value(L("scale")).toDouble(0);
        if (scale <= 0)
            throw Error(InvalidParams, QStringLiteral("scale must be > 0"));
        view->zoomable()->setScale(scale);
        return ok();
    });
    s->addMethod(L("view.level"), L("Show a level (floor)."), false,
                 schemaObject(props({{"level", T("integer")}}), req({"level"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        requireDoc()->setCurrentLevel(intParam(p, "level"));
        return ok();
    });

    // ---- layers
    s->addMethod(L("layer.list"), L("Layers of the active map."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QJsonArray list;
        for (Layer *layer : doc->map()->layers()) {
            QJsonObject o;
            o.insert(L("name"), layer->nameWithPrefix());
            o.insert(L("type"), layer->isTileLayer() ? L("tile") : layer->isObjectGroup() ? L("object") : L("other"));
            o.insert(L("level"), layer->level());
            o.insert(L("visible"), layer->isVisible());
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("layers"), list);
        return r;
    });

    s->addMethod(L("layer.add"), L("Add a tile layer, e.g. 1_Floor."), true,
                 schemaObject(props({{"name", T("string", "Name with level prefix")}}), req({"name"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString name = stringParam(p, "name");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("add layer %1").arg(name));
        runLua(doc, QStringLiteral("if layerNamed(%1) == nil then map:addLayer(map:newTileLayer(%1)) end")
               .arg(luaQuote(name)), true, ctx.label);
        return ok();
    });

    // ---- tiles
    const QJsonObject rectProps = props({{"layer", T("string", "e.g. 0_Floor")}, {"x", T("integer")}, {"y", T("integer")},
                                         {"w", T("integer")}, {"h", T("integer")},
                                         {"tile", T("string", "tileset_index, e.g. floors_exterior_street_01_0")}});

    s->addMethod(L("tile.get"), L("Tile name at x,y in a layer (empty = no tile)."), false,
                 schemaObject(props({{"layer", T("string")}, {"x", T("integer")}, {"y", T("integer")}}), req({"layer", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y");
        checkRect(doc, x, y, 1, 1);
        const LuaRun run = runLua(doc, QStringLiteral("result(tileLayerNamed(%1):tileNameAt(%2, %3) or '')")
                                  .arg(luaQuote(stringParam(p, "layer"))).arg(x).arg(y), false, ctx.label);
        QJsonObject r;
        r.insert(L("tile"), run.result.toString());
        return r;
    });

    s->addMethod(L("tile.set"), L("Set one tile."), true,
                 schemaObject(props({{"layer", T("string")}, {"x", T("integer")}, {"y", T("integer")}, {"tile", T("string")}}),
                              req({"layer", "x", "y", "tile"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y");
        checkRect(doc, x, y, 1, 1);
        const QString layer = stringParam(p, "layer"), tile = stringParam(p, "tile");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("set %1 at %2,%3 in %4").arg(tile).arg(x).arg(y).arg(layer));
        runLua(doc, QStringLiteral("setTileChecked(tileLayerNamed(%1), %2, %3, %4)")
               .arg(luaQuote(layer)).arg(x).arg(y).arg(luaQuote(tile)), true, ctx.label);
        followEdit(doc, x, y);
        return ok();
    });

    s->addMethod(L("tile.fill"), L("Fill a rectangle with one tile."), true,
                 schemaObject(rectProps, req({"layer", "x", "y", "w", "h", "tile"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y"), w = intParam(p, "w"), h = intParam(p, "h");
        checkRect(doc, x, y, w, h);
        const QString layer = stringParam(p, "layer"), tile = stringParam(p, "tile");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("fill %1x%2 at %3,%4 in %5 with %6").arg(w).arg(h).arg(x).arg(y).arg(layer, tile));
        runLua(doc, QStringLiteral("local l = tileLayerNamed(%1)\n"
                                   "for yy = %3, %3 + %5 - 1 do for xx = %2, %2 + %4 - 1 do setTileChecked(l, xx, yy, %6) end end")
               .arg(luaQuote(layer)).arg(x).arg(y).arg(w).arg(h).arg(luaQuote(tile)), true, ctx.label);
        followEdit(doc, x + w / 2, y + h / 2);
        return ok();
    });

    // ---- bulk edits: one Lua run and one undo step for any number of tiles
    QJsonObject paintItem = T("object", "{x, y, tile, layer?}; tile \"\" erases");
    QJsonObject paintList = T("array", "Tiles to set");
    paintList.insert(L("items"), paintItem);
    QJsonObject rowsSchema = T("array", "Rows of characters from (x, y); each char is looked up in legend; '.' and ' ' skip");
    rowsSchema.insert(L("items"), T("string"));
    s->addMethod(L("tile.paint"), L("Set many tiles at once (list, or rows + legend). Much faster than many tile.set calls."), true,
                 schemaObject(props({{"layer", T("string", "Default layer for every tile")},
                                     {"tiles", paintList},
                                     {"x", T("integer", "Origin for rows")}, {"y", T("integer", "Origin for rows")},
                                     {"rows", rowsSchema},
                                     {"legend", T("object", "char -> tile name (\"\" erases)")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString defLayer = p.value(L("layer")).toString();
        struct Cell { int x, y; QString layer, tile; };
        QVector<Cell> cells;
        for (const QJsonValue &v : p.value(L("tiles")).toArray()) {
            const QJsonObject o = v.toObject();
            cells.append({o.value(L("x")).toInt(), o.value(L("y")).toInt(),
                          o.value(L("layer")).toString(defLayer), o.value(L("tile")).toString()});
        }
        if (p.contains(L("rows"))) {
            const QJsonObject legend = p.value(L("legend")).toObject();
            const int ox = intParam(p, "x", 0), oy = intParam(p, "y", 0);
            const QJsonArray rows = p.value(L("rows")).toArray();
            for (int r = 0; r < rows.size(); ++r) {
                const QString row = rows.at(r).toString();
                for (int c = 0; c < row.size(); ++c) {
                    const QString key(row.at(c));
                    if (key == QLatin1String(".") || key == QLatin1String(" "))
                        continue;
                    if (!legend.contains(key))
                        throw Error(InvalidParams, QStringLiteral("rows[%1][%2]: '%3' is not in legend").arg(r).arg(c).arg(key));
                    cells.append({ox + c, oy + r, defLayer, legend.value(key).toString()});
                }
            }
        }
        if (cells.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Nothing to paint: give tiles or rows + legend"));
        int minX = INT_MAX, minY = INT_MAX, maxX = INT_MIN, maxY = INT_MIN;
        for (const Cell &c : cells) {
            if (c.layer.isEmpty())
                throw Error(InvalidParams, QStringLiteral("Tile at %1,%2 has no layer").arg(c.x).arg(c.y));
            checkRect(doc, c.x, c.y, 1, 1);
            minX = qMin(minX, c.x); minY = qMin(minY, c.y);
            maxX = qMax(maxX, c.x); maxY = qMax(maxY, c.y);
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("paint %1 tiles").arg(cells.size()));
        QString code;
        code.reserve(cells.size() * 48 + 256);
        code += QLatin1String("local L = {}\nlocal function lay(n) local l = L[n]; if l == nil then l = tileLayerNamed(n); L[n] = l end; return l end\n"
                              "local function put(n, x, y, t) local l = lay(n); if t == '' then l:erase(x, y, 1, 1) else setTileChecked(l, x, y, t) end end\n");
        for (const Cell &c : cells)
            code += QStringLiteral("put(%1,%2,%3,%4)\n").arg(luaQuote(c.layer)).arg(c.x).arg(c.y).arg(luaQuote(c.tile));
        runLua(doc, code, true, ctx.label);
        followEdit(doc, (minX + maxX) / 2, (minY + maxY) / 2);
        QJsonObject r;
        r.insert(L("painted"), cells.size());
        return r;
    });

    s->addMethod(L("wall.rect"), L("Walls around a room rectangle using one wall style (West, North, NorthWest corner, SouthEast pillar)."), true,
                 schemaObject(props({{"layer", T("string", "Default 0_Walls")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"west", T("string")}, {"north", T("string")},
                                     {"northWest", T("string")}, {"southEast", T("string")}}),
                              req({"x", "y", "w", "h", "west", "north", "northWest", "southEast"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y"), w = intParam(p, "w"), h = intParam(p, "h");
        if (w < 1 || h < 1)
            throw Error(InvalidParams, QStringLiteral("w and h must be >= 1"));
        checkRect(doc, x, y, w + 1, h + 1);
        const QString layer = stringParam(p, "layer", QStringLiteral("0_Walls"));
        const QString west = stringParam(p, "west"), north = stringParam(p, "north");
        const QString nw = stringParam(p, "northWest"), se = stringParam(p, "southEast");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("walls around %1x%2 at %3,%4 in %5").arg(w).arg(h).arg(x).arg(y).arg(layer));
        // Room tiles are x..x+w-1, y..y+h-1. East and south walls sit on the
        // next column/row, as in BuildingEd.
        runLua(doc, QStringLiteral(
                   "local l = tileLayerNamed(%1)\n"
                   "local x, y, w, h = %2, %3, %4, %5\n"
                   "for i = x + 1, x + w - 1 do setTileChecked(l, i, y, %7); setTileChecked(l, i, y + h, %7) end\n"
                   "for j = y + 1, y + h - 1 do setTileChecked(l, x, j, %6); setTileChecked(l, x + w, j, %6) end\n"
                   "setTileChecked(l, x, y, %8)\n"
                   "setTileChecked(l, x, y + h, %7)\n"
                   "setTileChecked(l, x + w, y, %6)\n"
                   "setTileChecked(l, x + w, y + h, %9)\n")
               .arg(luaQuote(layer)).arg(x).arg(y).arg(w).arg(h)
               .arg(luaQuote(west), luaQuote(north), luaQuote(nw), luaQuote(se)), true, ctx.label);
        followEdit(doc, x + w / 2, y + h / 2);
        return ok();
    });

    s->addMethod(L("tile.erase"), L("Erase tiles in a rectangle."), true,
                 schemaObject(props({{"layer", T("string")}, {"x", T("integer")}, {"y", T("integer")},
                                     {"w", T("integer")}, {"h", T("integer")}}), req({"layer", "x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y"), w = intParam(p, "w"), h = intParam(p, "h");
        checkRect(doc, x, y, w, h);
        const QString layer = stringParam(p, "layer");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("erase %1x%2 at %3,%4 in %5").arg(w).arg(h).arg(x).arg(y).arg(layer));
        runLua(doc, QStringLiteral("tileLayerNamed(%1):erase(%2, %3, %4, %5)")
               .arg(luaQuote(layer)).arg(x).arg(y).arg(w).arg(h), true, ctx.label);
        followEdit(doc, x + w / 2, y + h / 2);
        return ok();
    });

    s->addMethod(L("tile.replace"), L("Replace tile A with tile B (whole layer, or a rect)."), true,
                 schemaObject(props({{"layer", T("string")}, {"from", T("string")}, {"to", T("string", "Empty string erases")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}}),
                              req({"layer", "from", "to"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x", 0), y = intParam(p, "y", 0);
        const int w = intParam(p, "w", doc->map()->width() - x), h = intParam(p, "h", doc->map()->height() - y);
        checkRect(doc, x, y, w, h);
        const QString layer = stringParam(p, "layer");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("replace in %1").arg(layer));
        const LuaRun run = runLua(doc, QStringLiteral(
            "local l = tileLayerNamed(%1)\nlocal n = 0\n"
            "for yy = %4, %4 + %6 - 1 do for xx = %3, %3 + %5 - 1 do\n"
            "  if l:tileNameAt(xx, yy) == %2 then\n"
            "    if %7 == '' then l:clearTile(xx, yy) else setTileChecked(l, xx, yy, %7) end\n"
            "    n = n + 1\n"
            "  end\n"
            "end end\nresult(n)")
            .arg(luaQuote(layer), luaQuote(stringParam(p, "from"))).arg(x).arg(y).arg(w).arg(h)
            .arg(luaQuote(stringParam(p, "to"))), true, ctx.label);
        QJsonObject r;
        r.insert(L("replaced"), run.result.toInt());
        return r;
    });

    // ---- builders
    s->addMethod(L("room.build"),
                 L("Build a room: floor plus the four walls around the interior rect x,y,w,h, "
                   "with corner and post pieces, and optional door/window openings. One undo step."), true,
                 schemaObject(props({{"x", T("integer", "Interior left")}, {"y", T("integer", "Interior top")},
                                     {"w", T("integer", "Interior width")}, {"h", T("integer", "Interior height")},
                                     {"wall", T("string", "Wall tileset, e.g. walls_exterior_house_01 (pieces _0 W, _1 N, _2 NW, _3 SE, _8/_9 window, _10/_11 door)")},
                                     {"pieces", T("object", "Override pieces: west, north, northWest, southEast, westDoor, northDoor, westWindow, northWindow")},
                                     {"floor", T("string", "Floor tile; omit to keep the current floor")},
                                     {"level", T("integer", "Default 0")},
                                     {"openings", T("array", "[{side: north|south|west|east, at: offset along the side, type: door|window}]")}}),
                              req({"x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y"), w = intParam(p, "w"), h = intParam(p, "h");
        checkRect(doc, x, y, w + 1, h + 1);
        const int level = intParam(p, "level", 0);
        const QString base = stringParam(p, "wall", QStringLiteral("walls_exterior_house_01"));
        const QJsonObject over = p.value(L("pieces")).toObject();
        auto piece = [&](const char *key, int index) {
            const QString v = over.value(L(key)).toString();
            return v.isEmpty() ? QStringLiteral("%1_%2").arg(base).arg(index) : v;
        };
        const QString west = piece("west", 0), north = piece("north", 1);
        const QString northWest = piece("northWest", 2), southEast = piece("southEast", 3);
        const QString westWindow = piece("westWindow", 8), northWindow = piece("northWindow", 9);
        const QString westDoor = piece("westDoor", 10), northDoor = piece("northDoor", 11);
        const int x1 = x + w - 1, y1 = y + h - 1;

        QMap<QPair<int, int>, QString> walls;
        walls[{x, y}] = northWest;
        for (int xx = x + 1; xx <= x1; ++xx) walls[{xx, y}] = north;
        for (int xx = x; xx <= x1; ++xx) walls[{xx, y1 + 1}] = north;
        for (int yy = y + 1; yy <= y1; ++yy) walls[{x, yy}] = west;
        for (int yy = y; yy <= y1; ++yy) walls[{x1 + 1, yy}] = west;
        walls[{x1 + 1, y1 + 1}] = southEast;

        for (const QJsonValue &v : p.value(L("openings")).toArray()) {
            const QJsonObject o = v.toObject();
            const QString side = o.value(L("side")).toString().toLower();
            const int at = o.value(L("at")).toInt(-1);
            const bool door = o.value(L("type")).toString(L("door")).toLower() != L("window");
            const bool horizontal = side == L("north") || side == L("south");
            const int lo = (side == L("north") || side == L("west")) ? 1 : 0;
            const int hi = (horizontal ? w : h) - 1;
            if (!(horizontal || side == L("west") || side == L("east")))
                throw Error(InvalidParams, QStringLiteral("opening side must be north, south, west or east"));
            if (at < lo || at > hi)
                throw Error(InvalidParams, QStringLiteral("opening 'at' on %1 must be %2..%3").arg(side).arg(lo).arg(hi));
            QPair<int, int> key;
            if (side == L("north")) key = {x + at, y};
            else if (side == L("south")) key = {x + at, y1 + 1};
            else if (side == L("west")) key = {x, y + at};
            else key = {x1 + 1, y + at};
            walls[key] = horizontal ? (door ? northDoor : northWindow) : (door ? westDoor : westWindow);
        }

        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("room %1x%2 at %3,%4 with %5 wall pieces").arg(w).arg(h).arg(x).arg(y).arg(walls.size()));
        QString code = QStringLiteral("local wl = tileLayerNamed(%1)\n").arg(luaQuote(QStringLiteral("%1_Walls").arg(level)));
        const QString floor = stringParam(p, "floor", QString());
        if (!floor.isEmpty())
            code += QStringLiteral("local fl = tileLayerNamed(%1)\n"
                                   "for yy = %3, %4 do for xx = %5, %6 do setTileChecked(fl, xx, yy, %2) end end\n")
                    .arg(luaQuote(QStringLiteral("%1_Floor").arg(level)), luaQuote(floor))
                    .arg(y).arg(y1).arg(x).arg(x1);
        for (auto it = walls.cbegin(); it != walls.cend(); ++it)
            code += QStringLiteral("setTileChecked(wl, %1, %2, %3)\n").arg(it.key().first).arg(it.key().second).arg(luaQuote(it.value()));
        runLua(doc, code, true, ctx.label);
        centerOn(doc, x + w / 2, y + h / 2);
        QJsonObject r;
        r.insert(L("walls"), walls.size());
        r.insert(L("floorTiles"), floor.isEmpty() ? 0 : w * h);
        return r;
    });

    s->addMethod(L("road.build"),
                 L("Build a straight road with optional sidewalks on both sides. One undo step."), true,
                 schemaObject(props({{"x", T("integer", "Start of the asphalt")}, {"y", T("integer")},
                                     {"length", T("integer")}, {"width", T("integer", "Asphalt width, default 6")},
                                     {"direction", T("string", "ew (along x) or ns (along y), default ew")},
                                     {"tiles", T("array", "Asphalt tiles picked at random; default floors_exterior_street_01_16/17")},
                                     {"sidewalk", T("integer", "Sidewalk width on each side, default 2; 0 for none")},
                                     {"sidewalkTile", T("string", "Default floors_exterior_tilesandstone_01_0")},
                                     {"level", T("integer", "Default 0")}, {"seed", T("integer")}}),
                              req({"x", "y", "length"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int x = intParam(p, "x"), y = intParam(p, "y"), length = intParam(p, "length");
        const int width = intParam(p, "width", 6), side = intParam(p, "sidewalk", 2);
        const bool ns = stringParam(p, "direction", QStringLiteral("ew")).toLower() == L("ns");
        if (length < 1 || width < 1 || side < 0)
            throw Error(InvalidParams, QStringLiteral("length and width must be positive, sidewalk >= 0"));
        QRect asphalt = ns ? QRect(x, y, width, length) : QRect(x, y, length, width);
        QRect total = ns ? asphalt.adjusted(-side, 0, side, 0) : asphalt.adjusted(0, -side, 0, side);
        checkRect(doc, total.x(), total.y(), total.width(), total.height());
        QStringList tiles;
        for (const QJsonValue &v : p.value(L("tiles")).toArray())
            tiles << luaQuote(v.toString());
        if (tiles.isEmpty())
            tiles << luaQuote(L("floors_exterior_street_01_16")) << luaQuote(L("floors_exterior_street_01_17"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("road %1x%2 at %3,%4").arg(asphalt.width()).arg(asphalt.height()).arg(x).arg(y));
        const QString layer = luaQuote(QStringLiteral("%1_Floor").arg(intParam(p, "level", 0)));
        QString code = QStringLiteral("local fl = tileLayerNamed(%1)\nlocal t = {%2}\nmath.randomseed(%3)\n")
                .arg(layer, tiles.join(L(", "))).arg(intParam(p, "seed", 1));
        if (side > 0) {
            const QString walk = luaQuote(stringParam(p, "sidewalkTile", QStringLiteral("floors_exterior_tilesandstone_01_0")));
            code += QStringLiteral("for yy = %1, %2 do for xx = %3, %4 do setTileChecked(fl, xx, yy, %5) end end\n")
                    .arg(total.top()).arg(total.bottom()).arg(total.left()).arg(total.right()).arg(walk);
        }
        code += QStringLiteral("for yy = %1, %2 do for xx = %3, %4 do setTileChecked(fl, xx, yy, t[math.random(#t)]) end end\n")
                .arg(asphalt.top()).arg(asphalt.bottom()).arg(asphalt.left()).arg(asphalt.right());
        runLua(doc, code, true, ctx.label);
        followEdit(doc, total.center().x(), total.center().y());
        QJsonObject r;
        r.insert(L("asphaltTiles"), asphalt.width() * asphalt.height());
        r.insert(L("sidewalkTiles"), total.width() * total.height() - asphalt.width() * asphalt.height());
        return r;
    });

    s->addMethod(L("terrain.fromBmp"),
                 L("Paint the floor from a color image: each pixel becomes one tile, using the color rules of "
                   "Rules.txt (bitmap 0) or a palette you pass. One undo step."), true,
                 schemaObject(props({{"path", T("string", "PNG/BMP file")},
                                     {"x", T("integer", "Map x of the image's left edge, default 0")},
                                     {"y", T("integer", "Default 0")},
                                     {"palette", T("object", "{\"#RRGGBB\": tile or [tiles]}; overrides Rules.txt colors")},
                                     {"layer", T("string", "Default 0_Floor")}, {"seed", T("integer")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString path = stringParam(p, "path");
        QImage image(path);
        if (image.isNull())
            throw Error(InvalidParams, QStringLiteral("Could not read image %1").arg(QDir::toNativeSeparators(path)));
        const int ox = intParam(p, "x", 0), oy = intParam(p, "y", 0);
        checkRect(doc, ox, oy, image.width(), image.height());

        QHash<QRgb, QStringList> palette = rulesPalette();
        const QJsonObject custom = p.value(L("palette")).toObject();
        for (auto it = custom.begin(); it != custom.end(); ++it) {
            const QColor c(it.key());
            if (!c.isValid())
                throw Error(InvalidParams, QStringLiteral("Invalid palette color %1").arg(it.key()));
            QStringList list;
            if (it.value().isArray())
                for (const QJsonValue &v : it.value().toArray()) list << v.toString();
            else
                list << it.value().toString();
            palette[c.rgb() | 0xff000000u] = list;
        }

        QList<QRgb> used;
        QHash<QRgb, int> slot, count;
        int unknown = 0;
        QStringList rows;
        static const QString symbols = QStringLiteral(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!#$%&()*+,-/:;<=>?@^_`{|}~");
        for (int yy = 0; yy < image.height(); ++yy) {
            QString row;
            row.reserve(image.width());
            for (int xx = 0; xx < image.width(); ++xx) {
                const QRgb c = image.pixel(xx, yy) | 0xff000000u;
                if (!palette.contains(c)) {
                    ++unknown;
                    row += QLatin1Char('.');
                    continue;
                }
                if (!slot.contains(c)) {
                    if (used.size() >= symbols.size())
                        throw Error(InvalidParams, QStringLiteral("Too many distinct colors (max %1)").arg(symbols.size()));
                    slot.insert(c, used.size());
                    used << c;
                }
                ++count[c];
                row += symbols.at(slot.value(c));
            }
            rows << luaQuote(row);
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("paint %1x%2 at %3,%4 (%5 colors, %6 unmapped pixels)")
                                .arg(image.width()).arg(image.height()).arg(ox).arg(oy).arg(used.size()).arg(unknown));
        QStringList entries;
        for (int i = 0; i < used.size(); ++i) {
            QStringList names;
            for (const QString &t : palette.value(used.at(i)))
                names << luaQuote(t);
            entries << QStringLiteral("[%1] = {%2}").arg(luaQuote(QString(symbols.at(i))), names.join(L(", ")));
        }
        const QString code = QStringLiteral(
            "local fl = tileLayerNamed(%1)\nmath.randomseed(%2)\nlocal pal = {%3}\nlocal rows = {%4}\n"
            "for r = 1, #rows do local s = rows[r]\n"
            "  for c = 1, #s do local t = pal[s:sub(c, c)]\n"
            "    if t then setTileChecked(fl, %5 + c - 1, %6 + r - 1, t[math.random(#t)]) end\n"
            "  end\nend\n")
            .arg(luaQuote(stringParam(p, "layer", QStringLiteral("0_Floor"))))
            .arg(intParam(p, "seed", 1))
            .arg(entries.join(L(",\n")), rows.join(L(",\n")))
            .arg(ox).arg(oy);
        runLua(doc, code, true, ctx.label);
        followEdit(doc, ox + image.width() / 2, oy + image.height() / 2);
        QJsonObject r;
        r.insert(L("width"), image.width());
        r.insert(L("height"), image.height());
        r.insert(L("painted"), image.width() * image.height() - unknown);
        r.insert(L("unmapped"), unknown);
        QJsonObject perColor;
        for (QRgb c : used)
            perColor.insert(QColor(c).name(), count.value(c));
        r.insert(L("colors"), perColor);
        return r;
    });

    // ---- scripting
    s->addMethod(L("lua.exec"), L("Run Lua on the active map (global 'map', print() and result(v) are captured). "
                                  "All changes are one undo step."), true,
                 schemaObject(props({{"code", T("string")}}), req({"code"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const LuaRun run = runLua(doc, stringParam(p, "code"), !ctx.dryRun, ctx.label);
        QJsonObject r;
        r.insert(L("output"), QJsonArray::fromStringList(run.output));
        if (!run.result.isUndefined())
            r.insert(L("result"), run.result);
        return r;
    });
    registerGroundMethods(s);
    registerDataMethods(s);
}

} // namespace

namespace Tiled {
namespace Internal {

PzBridge::Server *startTileZedBridge(MainWindow *window)
{
    gWindow = window;
    Server *server = new Server(QStringLiteral("tilezed"), 47801, window);
    server->setMainWindow(window);
    server->setUndoStackProvider([]() -> QUndoStack* {
        MapDocument *doc = DocumentManager::instance()->currentDocument();
        return doc ? doc->undoStack() : nullptr;
    });
    server->setCaptureProvider(captureView);
    server->setInfoProvider([]() {
        QJsonObject o;
        MapDocument *doc = DocumentManager::instance()->currentDocument();
        o.insert(QStringLiteral("activeDoc"), doc ? QDir::toNativeSeparators(doc->fileName()) : QString());
        o.insert(QStringLiteral("docCount"), DocumentManager::instance()->documentCount());
        return o;
    });
    registerMethods(server);
    PzBridge::registerPathMethods(server);
    PzBridge::registerTilesReloadMethods(server);
    PzBridge::addTilesReloadAction(window);
    registerLiveMethods(server);
    // selection.changed event (debounced while the person drags).
    QTimer *selectionTimer = new QTimer(server);
    selectionTimer->setSingleShot(true);
    selectionTimer->setInterval(250);
    QObject::connect(selectionTimer, &QTimer::timeout, server, [server]() {
        if (MapDocument *doc = DocumentManager::instance()->currentDocument()) {
            QJsonObject o = regionJson(doc->tileSelection());
            o.insert(QStringLiteral("doc"), QDir::toNativeSeparators(doc->fileName()));
            server->emitEvent(QStringLiteral("selection.changed"), o);
        }
    });
    QObject::connect(DocumentManager::instance(), &DocumentManager::currentDocumentChanged, server,
                     [selectionTimer](MapDocument *doc) {
        if (!doc)
            return;
        QObject::connect(doc, &MapDocument::tileSelectionChanged, selectionTimer,
                         [selectionTimer]() { selectionTimer->start(); }, Qt::UniqueConnection);
    });
    if (MapDocument *doc = DocumentManager::instance()->currentDocument())
        QObject::connect(doc, &MapDocument::tileSelectionChanged, selectionTimer,
                         [selectionTimer]() { selectionTimer->start(); });
    // Names from the API plan for methods that were implemented under another name.
    server->addAlias(QStringLiteral("lot.convert"), QStringLiteral("lot.fromSelection"));
    if (!server->start())
        return server;
    Dock *dock = new Dock(server, window);
    window->addDockWidget(Qt::RightDockWidgetArea, dock);
    return server;
}

} // namespace Internal
} // namespace Tiled
