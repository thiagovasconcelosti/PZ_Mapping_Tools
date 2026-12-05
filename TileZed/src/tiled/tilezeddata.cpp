#include "tilezeddata.h"

#include "pzbridgeserver.h"
#include "tilezedbridgeutil.h"

#include "addremovelayer.h"
#include "addremovemapobject.h"
#include "addremovetileset.h"
#include "automapper.h"
#include "automapperwrapper.h"
#include "automappingmanager.h"
#include "bmpblender.h"
#include "changemapobject.h"
#include "changepolygon.h"
#include "changeproperties.h"
#include "changetileselection.h"
#include "documentmanager.h"
#include "erasetiles.h"
#include "luatiled.h"
#include "luatiletool.h"
#include "mainwindow.h"
#include "mapcomposite.h"
#include "mapdocument.h"
#include "mapmanager.h"
#include "mapobjectitem.h"
#include "mapview.h"
#include "movelayer.h"
#include "movemapobject.h"
#include "movemapobjecttogroup.h"
#include "preferences.h"
#include "rearrangetiles.h"
#include "renamelayer.h"
#include "resizemapobject.h"
#include "roomdefecator.h"
#include "texturepacker.h"
#include "tiledeffile.h"
#include "tilemetainfomgr.h"
#include "tilesetmanager.h"
#include "tmxmapreader.h"
#include "tmxmapwriter.h"
#include "zoomable.h"
#include "worlded/world.h"
#include "worlded/worldcell.h"
#include "worlded/worldedmgr.h"

#include "BuildingEditor/buildingtiles.h"
#include "BuildingEditor/simplefile.h"

#include "imagelayer.h"
#include "layer.h"
#include "map.h"
#include "maplevel.h"
#include "mapobject.h"
#include "maprenderer.h"
#include "objectgroup.h"
#include "properties.h"
#include "tile.h"
#include "tilelayer.h"
#include "tileset.h"

#include "../portablesettings.h"

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QPainter>
#include <QPolygonF>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <climits>
#include <functional>

using namespace Tiled;
using namespace Tiled::Internal;
using namespace PzBridge;
using namespace PzBridge::TileZedUtil;

namespace {

QJsonObject okObject()
{
    QJsonObject r;
    r.insert(L("ok"), true);
    return r;
}

QJsonObject rectJson(const QRect &r)
{
    QJsonObject o;
    o.insert(L("x"), r.x());
    o.insert(L("y"), r.y());
    o.insert(L("w"), r.width());
    o.insert(L("h"), r.height());
    return o;
}

QJsonObject rectFJson(const QRectF &r)
{
    QJsonObject o;
    o.insert(L("x"), r.x());
    o.insert(L("y"), r.y());
    o.insert(L("w"), r.width());
    o.insert(L("h"), r.height());
    return o;
}

QJsonObject dryRunObject(const QString &what)
{
    return dryRunResult(what).toObject();
}

QJsonObject arrayOf(const char *description, const QJsonObject &items)
{
    QJsonObject o = T("array", description);
    o.insert(L("items"), items);
    return o;
}

QJsonObject stringArray(const char *description)
{
    return arrayOf(description, T("string"));
}

int editDistance(const QString &a, const QString &b)
{
    const int n = a.size(), m = b.size();
    QVector<int> prev(m + 1), cur(m + 1);
    for (int j = 0; j <= m; ++j)
        prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = a.at(i - 1) == b.at(j - 1) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[m];
}

QStringList suggestions(const QString &query, const QStringList &candidates, int count = 5)
{
    const QString q = query.toLower();
    QStringList contains;
    QList<QPair<int, QString>> scored;
    for (const QString &c : candidates) {
        const QString lc = c.toLower();
        if (!q.isEmpty() && (lc.contains(q) || q.contains(lc)))
            contains << c;
        scored.append(qMakePair(editDistance(q, lc), c));
    }
    std::sort(scored.begin(), scored.end(), [](const QPair<int, QString> &x, const QPair<int, QString> &y) {
        return x.first < y.first || (x.first == y.first && x.second < y.second);
    });
    QStringList out;
    for (const QString &c : contains) {
        if (out.size() >= count)
            break;
        out << c;
    }
    for (const auto &s : scored) {
        if (out.size() >= count)
            break;
        if (!out.contains(s.second) && s.first <= qMax(3, q.size() / 2))
            out << s.second;
    }
    return out;
}

QJsonObject suggestionData(const QStringList &list)
{
    QJsonObject d;
    d.insert(L("didYouMean"), QJsonArray::fromStringList(list));
    return d;
}

QString didYouMean(const QStringList &list)
{
    return list.isEmpty() ? QString() : QStringLiteral(" (did you mean: %1?)").arg(list.join(QStringLiteral(", ")));
}

QString tileNameOf(Tile *tile)
{
    return tile ? BuildingEditor::BuildingTilesMgr::nameForTile(tile) : QString();
}

bool splitTileName(const QString &name, QString &tileset, int &index)
{
    const int us = name.lastIndexOf(QLatin1Char('_'));
    if (us <= 0 || us == name.size() - 1)
        return false;
    bool ok = false;
    index = name.mid(us + 1).toInt(&ok);
    if (!ok || index < 0)
        return false;
    tileset = name.left(us);
    return true;
}

Tileset *mapTileset(Map *map, const QString &name)
{
    for (Tileset *ts : map->tilesets())
        if (ts->name() == name)
            return ts;
    return nullptr;
}

QStringList catalogNames()
{
    return TileMetaInfoMgr::instance()->tilesetNames();
}

QString tileProblem(MapDocument *doc, const QString &name, QStringList *hints = nullptr)
{
    QString tsName;
    int index = -1;
    if (!splitTileName(name, tsName, index))
        return QStringLiteral("'%1' is not a tile name (expected tileset_index)").arg(name);
    Tileset *ts = doc ? mapTileset(doc->map(), tsName) : nullptr;
    if (!ts)
        ts = TileMetaInfoMgr::instance()->tileset(tsName);
    if (!ts) {
        QStringList names = catalogNames();
        if (doc)
            for (Tileset *t : doc->map()->tilesets())
                if (!names.contains(t->name()))
                    names << t->name();
        if (hints)
            *hints = suggestions(tsName, names);
        return QStringLiteral("Unknown tileset '%1'").arg(tsName);
    }
    if (ts->tileCount() > 0 && index >= ts->tileCount()) {
        if (hints)
            *hints = QStringList() << QStringLiteral("%1_%2").arg(tsName).arg(ts->tileCount() - 1);
        return QStringLiteral("Tileset '%1' has %2 tiles; index %3 does not exist").arg(tsName).arg(ts->tileCount()).arg(index);
    }
    return QString();
}

void requireTileName(MapDocument *doc, const QString &name)
{
    if (name.isEmpty())
        return;
    QStringList hints;
    const QString problem = tileProblem(doc, name, &hints);
    if (!problem.isEmpty())
        throw Error(InvalidParams, problem + didYouMean(hints), suggestionData(hints));
}

QStringList layerNames(Map *map, uint types = Layer::AnyLayerType)
{
    QStringList names;
    for (Layer *layer : map->layers())
        if (layer->type() & types)
            names << layer->nameWithPrefix();
    return names;
}

int findLayer(Map *map, const QString &name, uint types = Layer::AnyLayerType)
{
    const QList<Layer*> layers = map->layers();
    for (int i = 0; i < layers.size(); ++i)
        if ((layers[i]->type() & types) && layers[i]->nameWithPrefix() == name)
            return i;
    for (int i = 0; i < layers.size(); ++i)
        if ((layers[i]->type() & types) && layers[i]->name() == name)
            return i;
    return -1;
}

int requireLayerIndex(MapDocument *doc, const QString &name, uint types = Layer::AnyLayerType)
{
    if (name.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Missing layer name"));
    const int index = findLayer(doc->map(), name, types);
    if (index < 0) {
        const QStringList hints = suggestions(name, layerNames(doc->map(), types));
        throw Error(NotFound, QStringLiteral("Layer '%1' not found%2").arg(name, didYouMean(hints)), suggestionData(hints));
    }
    return index;
}

TileLayer *requireTileLayer(MapDocument *doc, const QString &name)
{
    return doc->map()->layerAt(requireLayerIndex(doc, name, Layer::TileLayerType))->asTileLayer();
}

ObjectGroup *requireObjectGroup(MapDocument *doc, const QString &name)
{
    return doc->map()->layerAt(requireLayerIndex(doc, name, Layer::ObjectGroupType))->asObjectGroup();
}

QString prefixedName(const QString &name, int level)
{
    int lv = 0;
    if (MapLevel::levelForLayer(name, &lv))
        return name;
    return QStringLiteral("%1_%2").arg(level).arg(name);
}

int insertIndexForLevel(Map *map, int level)
{
    int index = -1;
    const QList<Layer*> layers = map->layers();
    for (int i = 0; i < layers.size(); ++i) {
        if (layers[i]->level() == level)
            index = i + 1;
        else if (layers[i]->level() < level && index < 0)
            ;
    }
    if (index >= 0)
        return index;
    for (int i = 0; i < layers.size(); ++i)
        if (layers[i]->level() > level)
            return i;
    return layers.size();
}

QRect rectFrom(const QJsonObject &o, const QRect &fallback)
{
    if (o.contains(L("rect")) && o.value(L("rect")).isObject())
        return rectFrom(o.value(L("rect")).toObject(), fallback);
    if (!o.contains(L("x")) && !o.contains(L("y")) && !o.contains(L("w")) && !o.contains(L("h")))
        return fallback;
    return QRect(o.value(L("x")).toInt(fallback.x()), o.value(L("y")).toInt(fallback.y()),
                 o.value(L("w")).toInt(fallback.width()), o.value(L("h")).toInt(fallback.height()));
}

QRect mapRect(MapDocument *doc)
{
    return QRect(0, 0, doc->map()->width(), doc->map()->height());
}

QRect regionParam(MapDocument *doc, const QJsonObject &p, const char *key)
{
    QRect r = mapRect(doc);
    if (p.value(L(key)).isObject())
        r = rectFrom(p.value(L(key)).toObject(), r);
    else
        r = rectFrom(p, r);
    checkRect(doc, r.x(), r.y(), r.width(), r.height());
    return r;
}

QStringList stringList(const QJsonValue &v)
{
    QStringList out;
    if (v.isString())
        out << v.toString();
    for (const QJsonValue &e : v.toArray())
        out << e.toString();
    return out;
}

QJsonObject propertiesJson(const Properties &props)
{
    QJsonObject o;
    for (auto it = props.constBegin(); it != props.constEnd(); ++it)
        o.insert(it.key(), it.value());
    return o;
}

QString jsonToString(const QJsonValue &v)
{
    if (v.isString())
        return v.toString();
    if (v.isBool())
        return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (d == double(qint64(d)))
            return QString::number(qint64(d));
        return QString::number(d);
    }
    return QString();
}

QString pngBase64(const QImage &image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return QString::fromLatin1(bytes.toBase64());
}

QJsonObject imageResult(const QImage &image, const QString &path)
{
    QJsonObject r;
    r.insert(L("width"), image.width());
    r.insert(L("height"), image.height());
    if (!path.isEmpty()) {
        const QString abs = QFileInfo(path).absoluteFilePath();
        QDir().mkpath(QFileInfo(abs).absolutePath());
        if (!image.save(abs, "PNG"))
            throw Error(InternalError, QStringLiteral("Could not write %1").arg(QDir::toNativeSeparators(abs)));
        r.insert(L("path"), QDir::toNativeSeparators(abs));
    } else {
        r.insert(L("pngBase64"), pngBase64(image));
    }
    return r;
}

QString pathFromMapDir(MapDocument *doc, const QString &path)
{
    if (path.isEmpty() || !QFileInfo(path).isRelative() || doc->fileName().isEmpty())
        return QFileInfo(path).absoluteFilePath();
    return QFileInfo(QFileInfo(doc->fileName()).absoluteDir().filePath(path)).absoluteFilePath();
}


struct Grid
{
    QRect rect;
    QStringList palette;                // index 0 is always "" (empty cell)
    QMap<QString, QVector<int>> layers;
};

int paletteIndex(Grid &g, QHash<QString, int> &lookup, const QString &name)
{
    auto it = lookup.constFind(name);
    if (it != lookup.constEnd())
        return it.value();
    const int index = g.palette.size();
    g.palette << name;
    lookup.insert(name, index);
    return index;
}

bool layerSelected(Layer *layer, const QStringList &only)
{
    if (only.isEmpty())
        return true;
    return only.contains(layer->nameWithPrefix()) || only.contains(layer->name());
}

Grid gridFromMap(Map *map, const QRect &rect, const QStringList &only, const QRegion &mask, bool skipEmptyLayers)
{
    Grid g;
    g.rect = rect;
    g.palette << QString();
    QHash<QString, int> lookup;
    lookup.insert(QString(), 0);
    for (Layer *layer : map->layers()) {
        TileLayer *tl = layer->asTileLayer();
        if (!tl || !layerSelected(layer, only))
            continue;
        QVector<int> cells(rect.width() * rect.height(), 0);
        bool any = false;
        for (int y = 0; y < rect.height(); ++y) {
            for (int x = 0; x < rect.width(); ++x) {
                const QPoint mp(rect.x() + x, rect.y() + y);
                if (!mask.isEmpty() && !mask.contains(mp)) {
                    cells[y * rect.width() + x] = -1;
                    continue;
                }
                const QPoint local(mp.x() - tl->x(), mp.y() - tl->y());
                if (!tl->contains(local))
                    continue;
                const Cell &c = tl->cellAt(local);
                if (c.isEmpty())
                    continue;
                cells[y * rect.width() + x] = paletteIndex(g, lookup, tileNameOf(c.tile));
                any = true;
            }
        }
        if (any || !skipEmptyLayers)
            g.layers.insert(layer->nameWithPrefix(), cells);
    }
    return g;
}

QJsonObject gridToJson(const Grid &g)
{
    QJsonObject o;
    o.insert(L("version"), 1);
    o.insert(L("x"), g.rect.x());
    o.insert(L("y"), g.rect.y());
    o.insert(L("w"), g.rect.width());
    o.insert(L("h"), g.rect.height());
    o.insert(L("tiles"), QJsonArray::fromStringList(g.palette));
    QJsonObject layers;
    for (auto it = g.layers.constBegin(); it != g.layers.constEnd(); ++it) {
        QJsonArray rows;
        for (int y = 0; y < g.rect.height(); ++y) {
            QJsonArray row;
            for (int x = 0; x < g.rect.width(); ++x)
                row.append(it.value().at(y * g.rect.width() + x));
            rows.append(row);
        }
        layers.insert(it.key(), rows);
    }
    o.insert(L("layers"), layers);
    return o;
}

Grid gridFromJson(const QJsonObject &o)
{
    Grid g;
    const int w = o.value(L("w")).toInt(), h = o.value(L("h")).toInt();
    if (w <= 0 || h <= 0)
        throw Error(InvalidParams, QStringLiteral("Snapshot has no size (w, h)"));
    if (qint64(w) * h > 1024 * 1024)
        throw Error(InvalidParams, QStringLiteral("Snapshot is too large"));
    g.rect = QRect(o.value(L("x")).toInt(), o.value(L("y")).toInt(), w, h);
    const QJsonArray tiles = o.value(L("tiles")).toArray();
    const bool palette = !tiles.isEmpty();
    for (const QJsonValue &v : tiles)
        g.palette << v.toString();
    if (g.palette.isEmpty() || !g.palette.first().isEmpty())
        g.palette.prepend(QString());
    const int shift = (palette && !tiles.first().toString().isEmpty()) ? 1 : 0;
    QHash<QString, int> lookup;
    for (int i = 0; i < g.palette.size(); ++i)
        lookup.insert(g.palette.at(i), i);
    const QJsonObject layers = o.value(L("layers")).toObject();
    for (auto it = layers.constBegin(); it != layers.constEnd(); ++it) {
        QVector<int> cells(w * h, -1);
        const QJsonArray rows = it.value().toArray();
        if (rows.size() != h)
            throw Error(InvalidParams, QStringLiteral("Snapshot layer %1 has %2 rows, expected %3").arg(it.key()).arg(rows.size()).arg(h));
        for (int y = 0; y < h; ++y) {
            const QJsonArray row = rows.at(y).toArray();
            if (row.size() != w)
                throw Error(InvalidParams, QStringLiteral("Snapshot layer %1 row %2 has %3 cells, expected %4").arg(it.key()).arg(y).arg(row.size()).arg(w));
            for (int x = 0; x < w; ++x) {
                const QJsonValue v = row.at(x);
                int index = -1;
                if (v.isDouble()) {
                    index = v.toInt();
                    if (index >= 0)
                        index += shift;
                    if (index >= g.palette.size())
                        throw Error(InvalidParams, QStringLiteral("Snapshot layer %1 uses tile index %2 that is not in tiles").arg(it.key()).arg(index));
                } else if (v.isString()) {
                    index = paletteIndex(g, lookup, v.toString());
                }
                cells[y * w + x] = index;
            }
        }
        g.layers.insert(it.key(), cells);
    }
    return g;
}

Grid gridFromValue(const QJsonValue &v)
{
    if (v.isObject())
        return gridFromJson(v.toObject());
    if (v.isString()) {
        QFile file(v.toString());
        if (!file.open(QIODevice::ReadOnly))
            throw Error(NotFound, QStringLiteral("Could not read snapshot %1").arg(QDir::toNativeSeparators(v.toString())));
        const QJsonDocument d = QJsonDocument::fromJson(file.readAll());
        if (!d.isObject())
            throw Error(InvalidParams, QStringLiteral("%1 is not a snapshot JSON file").arg(QDir::toNativeSeparators(v.toString())));
        return gridFromJson(d.object());
    }
    throw Error(InvalidParams, QStringLiteral("Expected a snapshot object or a .json path"));
}

QString shiftLayerLevel(const QString &name, int levelDelta)
{
    if (levelDelta == 0)
        return name;
    int level = 0;
    if (!MapLevel::levelForLayer(name, &level))
        return QStringLiteral("%1_%2").arg(levelDelta).arg(name);
    return QStringLiteral("%1_%2").arg(level + levelDelta).arg(MapLevel::layerNameWithoutPrefix(name));
}

struct PlaceResult
{
    int painted = 0;
    int erased = 0;
    QStringList newLayers;
    QRect bounds;
};

PlaceResult placeGrid(MapDocument *doc, const Grid &g, int ox, int oy, int levelDelta, bool eraseEmpty,
                      bool createLayers, const QStringList &only, bool dryRun, const QString &label)
{
    PlaceResult res;
    Map *map = doc->map();
    const QRect target(ox, oy, g.rect.width(), g.rect.height());
    const QRect clipped = target & mapRect(doc);
    if (clipped.isEmpty())
        throw Error(OutOfBounds, QStringLiteral("Placement %1,%2 %3x%4 is outside the map").arg(ox).arg(oy).arg(target.width()).arg(target.height()));
    for (int i = 1; i < g.palette.size(); ++i)
        requireTileName(doc, g.palette.at(i));
    QString code;
    code += QLatin1String("local L = {}\n"
                          "local function lay(n) local l = L[n]; if l == nil then l = layerNamed(n);"
                          " if l == nil then map:addLayer(map:newTileLayer(n)); l = layerNamed(n) end;"
                          " l = l:asTileLayer(); if l == nil then error('not a tile layer: ' .. n) end; L[n] = l end; return l end\n"
                          "local T = {");
    QStringList quoted;
    for (const QString &t : g.palette)
        quoted << luaQuote(t);
    code += quoted.join(QLatin1Char(','));
    code += QLatin1String("}\nlocal function put(n, x, y, i) local l = lay(n); local t = T[i + 1];"
                          " if t == '' then l:clearTile(x, y) else setTileChecked(l, x, y, t) end end\n");
    for (auto it = g.layers.constBegin(); it != g.layers.constEnd(); ++it) {
        if (!only.isEmpty() && !only.contains(it.key()))
            continue;
        const QString name = shiftLayerLevel(it.key(), levelDelta);
        if (findLayer(map, name, Layer::TileLayerType) < 0) {
            if (findLayer(map, name) >= 0)
                throw Error(InvalidParams, QStringLiteral("%1 is not a tile layer").arg(name));
            if (!createLayers)
                throw Error(NotFound, QStringLiteral("Layer '%1' not found (pass createLayers:true)").arg(name));
            int lv = 0;
            if (!MapLevel::levelForLayer(name, &lv))
                throw Error(InvalidParams, QStringLiteral("Layer name %1 has no level prefix").arg(name));
            res.newLayers << name;
        }
        const QString q = luaQuote(name);
        for (int y = 0; y < g.rect.height(); ++y) {
            for (int x = 0; x < g.rect.width(); ++x) {
                const int index = it.value().at(y * g.rect.width() + x);
                if (index < 0 || (index == 0 && !eraseEmpty))
                    continue;
                const QPoint mp(ox + x, oy + y);
                if (!clipped.contains(mp))
                    continue;
                code += QStringLiteral("put(%1,%2,%3,%4)\n").arg(q).arg(mp.x()).arg(mp.y()).arg(index);
                if (index == 0)
                    ++res.erased;
                else
                    ++res.painted;
                res.bounds |= QRect(mp, QSize(1, 1));
            }
        }
    }
    if (!dryRun && (res.painted || res.erased || !res.newLayers.isEmpty())) {
        runLua(doc, code, true, label);
        if (!res.bounds.isEmpty())
            followEdit(doc, res.bounds.center().x(), res.bounds.center().y());
    }
    return res;
}

QJsonObject placeResultJson(const PlaceResult &r, bool dryRun)
{
    QJsonObject o;
    if (dryRun)
        o.insert(L("dryRun"), true);
    o.insert(L("painted"), r.painted);
    o.insert(L("erased"), r.erased);
    if (!r.newLayers.isEmpty())
        o.insert(L("newLayers"), QJsonArray::fromStringList(r.newLayers));
    if (!r.bounds.isEmpty())
        o.insert(L("bounds"), rectJson(r.bounds));
    return o;
}

QHash<QString, QJsonObject> &stamps()
{
    static QHash<QString, QJsonObject> s;
    return s;
}


QString luaDir()
{
    return Preferences::instance()->luaPath();
}

QStringList luaToolFiles()
{
    QStringList files;
    files << Preferences::instance()->configPath(QLatin1String("LuaTools.txt"));
    files << QDir(Preferences::instance()->appConfigPath()).filePath(QLatin1String("LuaTools.txt"));
    QStringList out;
    QSet<QString> seen;
    for (const QString &f : files) {
        QFileInfo info(f);
        if (!info.isFile())
            continue;
        const QString id = (info.canonicalFilePath().isEmpty() ? info.absoluteFilePath() : info.canonicalFilePath()).toLower();
        if (seen.contains(id))
            continue;
        seen.insert(id);
        out << info.absoluteFilePath();
    }
    return out;
}

QList<Lua::LuaToolInfo> luaTools(QStringList *errors)
{
    QList<Lua::LuaToolInfo> tools;
    for (const QString &f : luaToolFiles()) {
        Lua::LuaToolFile file;
        if (file.read(f))
            tools += file.takeTools();
        else if (errors)
            *errors << file.errorString();
    }
    return tools;
}

QString luaPathLiteral(const QString &path)
{
    return luaQuote(QDir::fromNativeSeparators(path));
}

QString toolHarness(const QString &script, MapDocument *doc, int currentLayer)
{
    const QString name = QFileInfo(script).fileName();
    QStringList dataDirs;
    dataDirs << luaPathLiteral(Preferences::instance()->configPath(QLatin1String("lua")))
             << luaPathLiteral(luaDir());
    Q_UNUSED(doc)
    return QStringLiteral(
        "scriptDirectory = %1\n"
        "local __dataDirs = {%2}\n"
        "function loadToolData(f)\n"
        "  for _, d in ipairs(__dataDirs) do\n"
        "    local p = d .. '/tool-' .. f .. '-data.lua'\n"
        "    local fh = io.open(p, 'r')\n"
        "    if fh then fh:close(); dofile(p) end\n"
        "  end\n"
        "end\n"
        "__pzb_applied = 0\n"
        "self = {}\n"
        "function self:setCursorType(t) end\n"
        "function self:currentLayer() local l = map:layerAt(%3); if l then return l:asTileLayer() end; return nil end\n"
        "function self:applyChanges(text) __pzb_applied = __pzb_applied + 1 end\n"
        "function self:angle(x1, y1, x2, y2) local a = (math.atan2 or math.atan)(-(y2 - y1), x2 - x1) * 180 / math.pi;"
        " if a < 0 then a = a + 360 end; return math.floor(a) end\n"
        "function self:clearToolTiles() end\n"
        "function self:setToolTile(...) end\n"
        "function self:clearToolNoBlends() end\n"
        "function self:setToolNoBlend(...) end\n"
        "function self:clearDistanceIndicators() end\n"
        "function self:indicateDistance(...) end\n"
        "function self:dragged() return __pzb_dragged == true end\n"
        "dofile(%4)\n"
        "local __opts = {}\n"
        "if type(options) == 'function' then __opts = options() or {} end\n")
        .arg(luaPathLiteral(QFileInfo(script).absolutePath()), dataDirs.join(QLatin1Char(',')))
        .arg(currentLayer)
        .arg(luaPathLiteral(script))
        + QStringLiteral("-- %1\n").arg(name);
}

QString luaValue(const QJsonValue &v)
{
    if (v.isBool())
        return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (v.isDouble())
        return QString::number(v.toDouble(), 'g', 15);
    if (v.isString())
        return luaQuote(v.toString());
    if (v.isArray()) {
        QStringList items;
        for (const QJsonValue &e : v.toArray())
            items << luaValue(e);
        return QStringLiteral("{%1}").arg(items.join(QLatin1Char(',')));
    }
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        QStringList items;
        for (auto it = o.begin(); it != o.end(); ++it)
            items << QStringLiteral("[%1]=%2").arg(luaQuote(it.key()), luaValue(it.value()));
        return QStringLiteral("{%1}").arg(items.join(QLatin1Char(',')));
    }
    return QStringLiteral("nil");
}

QString findLuaScript(const QString &name)
{
    if (QFileInfo(name).isAbsolute())
        return QFileInfo::exists(name) ? QFileInfo(name).absoluteFilePath() : QString();
    QStringList dirs;
    dirs << luaDir() << Preferences::instance()->configPath(QLatin1String("lua"));
    for (const QString &d : dirs) {
        for (const QString &candidate : {name, name + QLatin1String(".lua")}) {
            const QString f = QDir(d).filePath(candidate);
            if (QFileInfo(f).isFile())
                return QFileInfo(f).absoluteFilePath();
        }
    }
    return QString();
}

QString scriptDescription(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    QStringList lines;
    while (!file.atEnd() && lines.size() < 6) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (!line.startsWith(QLatin1String("--")))
            break;
        const QString text = line.mid(2).remove(QLatin1Char('=')).trimmed();
        if (!text.isEmpty())
            lines << text;
    }
    return lines.join(QLatin1Char(' '));
}


enum WallRole {
    RoleNone = 0,
    RoleWest,
    RoleNorth,
    RoleNorthWest,
    RoleSouthEast,
    RoleWestDoor,
    RoleNorthDoor,
    RoleWestWindow,
    RoleNorthWindow
};

struct WallTables
{
    QHash<QString, int> role;
    QHash<QString, QString> northWestFor;
    QHash<QString, QString> southEastFor;
    QHash<QString, QChar> doorSide;
    QHash<QString, QChar> windowSide;
    QHash<QString, QChar> frameSide;
};

bool isWestRole(int r) { return r == RoleWest || r == RoleNorthWest || r == RoleWestDoor || r == RoleWestWindow; }
bool isNorthRole(int r) { return r == RoleNorth || r == RoleNorthWest || r == RoleNorthDoor || r == RoleNorthWindow; }

WallTables buildWallTables()
{
    using namespace BuildingEditor;
    WallTables t;
    BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
    auto nameOf = [](BuildingTile *bt) { return (bt && !bt->isNone()) ? bt->name() : QString(); };
    QList<BuildingTileCategory*> cats;
    if (mgr->catEWalls()) cats << mgr->catEWalls();
    if (mgr->catIWalls()) cats << mgr->catIWalls();
    for (BuildingTileCategory *cat : cats) {
        for (BuildingTileEntry *entry : cat->entries()) {
            const QString nw = nameOf(entry->tile(BTC_Walls::NorthWest));
            const QString se = nameOf(entry->tile(BTC_Walls::SouthEast));
            const QPair<int, int> roles[] = {
                {BTC_Walls::West, RoleWest}, {BTC_Walls::North, RoleNorth},
                {BTC_Walls::NorthWest, RoleNorthWest}, {BTC_Walls::SouthEast, RoleSouthEast},
                {BTC_Walls::WestWindow, RoleWestWindow}, {BTC_Walls::NorthWindow, RoleNorthWindow},
                {BTC_Walls::WestDoor, RoleWestDoor}, {BTC_Walls::NorthDoor, RoleNorthDoor}};
            for (const auto &r : roles) {
                const QString n = nameOf(entry->tile(r.first));
                if (n.isEmpty())
                    continue;
                if (!t.role.contains(n))
                    t.role.insert(n, r.second);
                if (!nw.isEmpty() && !t.northWestFor.contains(n))
                    t.northWestFor.insert(n, nw);
                if (!se.isEmpty() && !t.southEastFor.contains(n))
                    t.southEastFor.insert(n, se);
            }
            for (int i = 0; i < BTC_Walls::NUM_WINDOW_FRAMES; ++i) {
                const QString w = nameOf(entry->tile(BTC_Walls::WestWindow1 + i * 2));
                const QString n = nameOf(entry->tile(BTC_Walls::NorthWindow1 + i * 2));
                if (!w.isEmpty() && !t.role.contains(w)) t.role.insert(w, RoleWestWindow);
                if (!n.isEmpty() && !t.role.contains(n)) t.role.insert(n, RoleNorthWindow);
            }
        }
    }
    if (BuildingTileCategory *cat = mgr->catDoors()) {
        for (BuildingTileEntry *entry : cat->entries()) {
            const QPair<int, QChar> sides[] = {{BTC_Doors::West, QLatin1Char('W')}, {BTC_Doors::North, QLatin1Char('N')},
                                               {BTC_Doors::WestOpen, QLatin1Char('W')}, {BTC_Doors::NorthOpen, QLatin1Char('N')}};
            for (const auto &s : sides) {
                const QString n = nameOf(entry->tile(s.first));
                if (!n.isEmpty())
                    t.doorSide.insert(n, s.second);
            }
        }
    }
    if (BuildingTileCategory *cat = mgr->catWindows()) {
        for (BuildingTileEntry *entry : cat->entries()) {
            const QString w = nameOf(entry->tile(BTC_Windows::West));
            const QString n = nameOf(entry->tile(BTC_Windows::North));
            if (!w.isEmpty()) t.windowSide.insert(w, QLatin1Char('W'));
            if (!n.isEmpty()) t.windowSide.insert(n, QLatin1Char('N'));
        }
    }
    if (BuildingTileCategory *cat = mgr->catDoorFrames()) {
        for (BuildingTileEntry *entry : cat->entries()) {
            const QString w = nameOf(entry->tile(BTC_DoorFrames::West));
            const QString n = nameOf(entry->tile(BTC_DoorFrames::North));
            if (!w.isEmpty()) t.frameSide.insert(w, QLatin1Char('W'));
            if (!n.isEmpty()) t.frameSide.insert(n, QLatin1Char('N'));
        }
    }
    return t;
}

int wallRole(const WallTables &t, const QString &name, QString *nw = nullptr, QString *se = nullptr)
{
    auto it = t.role.constFind(name);
    if (it != t.role.constEnd()) {
        if (nw) *nw = t.northWestFor.value(name);
        if (se) *se = t.southEastFor.value(name);
        return it.value();
    }
    QString ts;
    int index = 0;
    if (!splitTileName(name, ts, index) || !ts.startsWith(QLatin1String("walls_")))
        return RoleNone;
    const int base = index - index % 16;
    if (nw) *nw = QStringLiteral("%1_%2").arg(ts).arg(base + 2);
    if (se) *se = QStringLiteral("%1_%2").arg(ts).arg(base + 3);
    switch (index % 16) {
    case 0: return RoleWest;
    case 1: return RoleNorth;
    case 2: return RoleNorthWest;
    case 3: return RoleSouthEast;
    case 8: return RoleWestWindow;
    case 9: return RoleNorthWindow;
    case 10: return RoleWestDoor;
    case 11: return RoleNorthDoor;
    default: return RoleNone;
    }
}

struct CurbPiece
{
    QString style;
    bool farSide = false;
    bool sunken = false;
    QString role;
};

QString configFile(const QString &name)
{
    const QStringList candidates = {
        Preferences::instance()->configPath(name),
        QDir(Preferences::instance()->appConfigPath()).filePath(name),
        QDir(PortableSettings::sharedConfigurationPath()).filePath(name)};
    for (const QString &c : candidates)
        if (QFileInfo(c).isFile())
            return c;
    return QString();
}

QHash<QString, CurbPiece> curbPieces()
{
    QHash<QString, CurbPiece> pieces;
    const QString path = configFile(QStringLiteral("Curbs.txt"));
    if (path.isEmpty())
        return pieces;
    SimpleFile file;
    if (!file.read(path))
        return pieces;
    for (const SimpleFileBlock &curb : file.blocks) {
        if (curb.name != QLatin1String("curb"))
            continue;
        const QString style = curb.value("label");
        for (const SimpleFileBlock &side : curb.blocks) {
            const bool farSide = side.name == QLatin1String("far");
            for (const SimpleFileKeyValue &kv : side.values) {
                CurbPiece p; p.style = style; p.farSide = farSide; p.role = kv.name;
                if (!kv.value.isEmpty()) pieces.insert(kv.value, p);
            }
            for (const SimpleFileBlock &sunken : side.blocks) {
                for (const SimpleFileKeyValue &kv : sunken.values) {
                    CurbPiece p; p.style = style; p.farSide = farSide; p.sunken = true; p.role = kv.name;
                    if (!kv.value.isEmpty()) pieces.insert(kv.value, p);
                }
            }
        }
    }
    return pieces;
}

struct BlendDef
{
    QString layer;
    QSet<QString> mainTiles;
    QSet<QString> exclude;
    BmpBlend::Direction dir;
    QString mainName;
    QString key;
};

struct BlendTables
{
    QHash<QString, QList<BlendDef>> byTile;
    QString source;
};

BlendTables buildBlendTables(Map *map)
{
    BlendTables t;
    QHash<QString, QStringList> aliases;
    QList<BmpBlend*> blends;
    QList<BmpBlend*> owned;
    for (BmpAlias *a : map->bmpSettings()->aliases())
        aliases.insert(a->name, a->tiles);
    blends = map->bmpSettings()->blends();
    t.source = QStringLiteral("map");
    if (blends.isEmpty()) {
        const QString dir = PortableSettings::sharedConfigurationPath();
        BmpRulesFile rules;
        if (rules.read(QDir(dir).filePath(QStringLiteral("Rules.txt")))) {
            aliases.clear();
            for (BmpAlias *a : rules.aliases())
                aliases.insert(a->name, a->tiles);
            BmpBlendsFile file;
            if (file.read(QDir(dir).filePath(QStringLiteral("Blends.txt")), rules.aliases())) {
                owned = file.blendsCopy();
                blends = owned;
                t.source = QDir::toNativeSeparators(QDir(dir).filePath(QStringLiteral("Blends.txt")));
            }
        }
    }
    auto resolve = [&aliases](const QString &n) {
        QSet<QString> out;
        if (aliases.contains(n))
            for (const QString &s : aliases.value(n)) out.insert(s);
        else if (!n.isEmpty())
            out.insert(n);
        return out;
    };
    for (BmpBlend *b : blends) {
        BlendDef d;
        d.layer = b->targetLayer;
        d.mainTiles = resolve(b->mainTile);
        for (const QString &e : b->ExclusionList)
            d.exclude += resolve(e);
        d.dir = b->dir;
        d.mainName = b->mainTile;
        d.key = b->mainTile + QLatin1Char('/') + b->dirAsString();
        for (const QString &bt : resolve(b->blendTile))
            t.byTile[bt].append(d);
    }
    qDeleteAll(owned);
    return t;
}

struct LintIssue
{
    QString rule;
    int x, y;
    QString layer;
    QString message;
    QString suggestion;
    bool fixable = false;
};

struct FixOp
{
    QString layer;
    int x, y;
    QString tile;
};

struct LevelCells
{
    int level;
    QList<TileLayer*> layers;
    TileLayer *floor = nullptr;
};

QString cellTile(TileLayer *tl, int x, int y)
{
    if (!tl)
        return QString();
    const QPoint local(x - tl->x(), y - tl->y());
    if (!tl->contains(local))
        return QString();
    const Cell &c = tl->cellAt(local);
    return c.isEmpty() ? QString() : tileNameOf(c.tile);
}

bool layerNameHas(TileLayer *tl, const char *part)
{
    return tl->name().contains(QLatin1String(part), Qt::CaseInsensitive);
}

TileLayer *findTileLayerAt(const LevelCells &lc, const QString &name)
{
    for (TileLayer *tl : lc.layers)
        if (tl->name() == name)
            return tl;
    return nullptr;
}

struct LintContext
{
    MapDocument *doc;
    QRect region;
    QSet<QString> rules;
    int limit;
    QJsonObject options;
    QList<LintIssue> issues;
    QList<FixOp> fixes;
    QMap<QString, int> counts;
    bool truncated = false;

    bool wants(const char *rule) const { return rules.isEmpty() || rules.contains(L(rule)); }
    void add(const LintIssue &i)
    {
        counts[i.rule] += 1;
        if (issues.size() >= limit) { truncated = true; return; }
        issues.append(i);
    }
};

const char *const LintRules[] = {
    "missing-tile", "orphan-blend", "duplicate-blend", "curb", "wall-corner",
    "opening-outside-wall", "traffic-line", "wrong-layer", "cell-border"};

QList<LevelCells> levelCells(Map *map)
{
    QMap<int, LevelCells> by;
    for (TileLayer *tl : map->tileLayers()) {
        LevelCells &lc = by[tl->level()];
        lc.level = tl->level();
        lc.layers.append(tl);
        if (!lc.floor && tl->name() == QLatin1String("Floor"))
            lc.floor = tl;
    }
    return by.values();
}

QStringList optionList(const QJsonObject &o, const char *key, const QStringList &fallback)
{
    const QStringList v = stringList(o.value(L(key)));
    return v.isEmpty() ? fallback : v;
}

bool startsWithAny(const QString &s, const QStringList &prefixes)
{
    for (const QString &p : prefixes)
        if (s.startsWith(p))
            return true;
    return false;
}

void lintMissingTiles(LintContext &c, const QList<LevelCells> &levels)
{
    QSet<QString> catalog;
    for (const QString &n : catalogNames())
        catalog.insert(n);
    QSet<Tileset*> reportedSets;
    for (const LevelCells &lc : levels) {
        for (TileLayer *tl : lc.layers) {
            const QRect r = c.region & tl->bounds();
            for (int y = r.top(); y <= r.bottom(); ++y) {
                for (int x = r.left(); x <= r.right(); ++x) {
                    const Cell &cell = tl->cellAt(x - tl->x(), y - tl->y());
                    if (cell.isEmpty())
                        continue;
                    Tile *tile = cell.tile;
                    Tileset *ts = tile->tileset();
                    QString problem;
                    QString hint;
                    if (ts->isMissing() || (tile->image().isNull() && !tile->hasResolvedSource())) {
                        problem = QStringLiteral("tile %1 has no image (tileset sheet not loaded)").arg(tileNameOf(tile));
                        hint = QStringLiteral("check tiles.missing for the expected sheet path, or replace the tile");
                    } else if (!catalog.isEmpty() && !catalog.contains(ts->name())) {
                        problem = QStringLiteral("tileset %1 is not in Tilesets.txt").arg(ts->name());
                        const QStringList s = suggestions(ts->name(), catalog.values(), 3);
                        hint = s.isEmpty() ? QStringLiteral("add the sheet to Tilesets.txt or replace the tile")
                                           : QStringLiteral("did you mean %1?").arg(s.join(QStringLiteral(", ")));
                    }
                    if (problem.isEmpty())
                        continue;
                    if (reportedSets.contains(ts) && c.counts.value(QStringLiteral("missing-tile")) > 200) {
                        c.counts[QStringLiteral("missing-tile")] += 1;
                        continue;
                    }
                    reportedSets.insert(ts);
                    c.add({QStringLiteral("missing-tile"), x, y, tl->nameWithPrefix(), problem, hint, false});
                }
            }
        }
    }
}

void lintBlends(LintContext &c, const QList<LevelCells> &levels)
{
    const BlendTables bt = buildBlendTables(c.doc->map());
    if (bt.byTile.isEmpty())
        return;
    const QRect bounds = mapRect(c.doc);
    for (const LevelCells &lc : levels) {
        for (int y = c.region.top(); y <= c.region.bottom(); ++y) {
            for (int x = c.region.left(); x <= c.region.right(); ++x) {
                QHash<QString, TileLayer*> seenTile;
                QHash<QString, TileLayer*> seenKey;
                for (TileLayer *tl : lc.layers) {
                    if (tl == lc.floor)
                        continue;
                    const QString name = cellTile(tl, x, y);
                    if (name.isEmpty())
                        continue;
                    auto it = bt.byTile.constFind(name);
                    if (it == bt.byTile.constEnd())
                        continue;
                    const QList<BlendDef> &defs = it.value();
                    if (c.wants("duplicate-blend")) {
                        QString dupWith;
                        if (seenTile.contains(name))
                            dupWith = seenTile.value(name)->nameWithPrefix();
                        else
                            for (const BlendDef &d : defs)
                                if (seenKey.contains(d.key)) { dupWith = seenKey.value(d.key)->nameWithPrefix(); break; }
                        if (!dupWith.isEmpty()) {
                            c.add({QStringLiteral("duplicate-blend"), x, y, tl->nameWithPrefix(),
                                   QStringLiteral("blend %1 repeats the blend already in %2").arg(name, dupWith),
                                   QStringLiteral("erase the copy in %1").arg(tl->nameWithPrefix()), true});
                            c.fixes.append({tl->nameWithPrefix(), x, y, QString()});
                            continue;
                        }
                        seenTile.insert(name, tl);
                        for (const BlendDef &d : defs)
                            seenKey.insert(d.key, tl);
                    }
                    if (!c.wants("orphan-blend") || !lc.floor)
                        continue;
                    auto terrain = [&](int dx, int dy, bool *edge) {
                        if (!bounds.contains(x + dx, y + dy)) { *edge = true; return QString(); }
                        return cellTile(lc.floor, x + dx, y + dy);
                    };
                    const QString own = cellTile(lc.floor, x, y);
                    bool justified = false, edge = false;
                    QString wanted;
                    for (const BlendDef &d : defs) {
                        wanted = d.mainName;
                        if (d.mainTiles.contains(own) || d.exclude.contains(own))
                            continue;
                        QString a, b;
                        bool needTwo = false;
                        switch (d.dir) {
                        case BmpBlend::N: a = terrain(0, -1, &edge); break;
                        case BmpBlend::S: a = terrain(0, 1, &edge); break;
                        case BmpBlend::E: a = terrain(1, 0, &edge); break;
                        case BmpBlend::W: a = terrain(-1, 0, &edge); break;
                        case BmpBlend::NE: a = terrain(0, -1, &edge); b = terrain(1, 0, &edge); needTwo = true; break;
                        case BmpBlend::SE: a = terrain(0, 1, &edge); b = terrain(1, 0, &edge); needTwo = true; break;
                        case BmpBlend::NW: a = terrain(0, -1, &edge); b = terrain(-1, 0, &edge); needTwo = true; break;
                        case BmpBlend::SW: a = terrain(0, 1, &edge); b = terrain(-1, 0, &edge); needTwo = true; break;
                        default: break;
                        }
                        if (d.mainTiles.contains(a) && (!needTwo || d.mainTiles.contains(b))) {
                            justified = true;
                            break;
                        }
                    }
                    if (justified || edge)
                        continue;
                    c.add({QStringLiteral("orphan-blend"), x, y, tl->nameWithPrefix(),
                           QStringLiteral("blend %1 has no %2 terrain next to it in %3").arg(name, wanted, lc.floor->nameWithPrefix()),
                           QStringLiteral("erase the blend or paint %1 on the neighbouring floor").arg(wanted), true});
                    c.fixes.append({tl->nameWithPrefix(), x, y, QString()});
                }
            }
        }
    }
}

void lintCurbs(LintContext &c, const QList<LevelCells> &levels)
{
    const QHash<QString, CurbPiece> pieces = curbPieces();
    if (pieces.isEmpty())
        return;
    const QRect bounds = mapRect(c.doc);
    for (const LevelCells &lc : levels) {
        QHash<QPoint, QPair<CurbPiece, TileLayer*>> curbs;
        const QRect scan = c.region.adjusted(-1, -1, 1, 1) & bounds;
        for (TileLayer *tl : lc.layers) {
            for (int y = scan.top(); y <= scan.bottom(); ++y)
                for (int x = scan.left(); x <= scan.right(); ++x) {
                    auto it = pieces.constFind(cellTile(tl, x, y));
                    if (it != pieces.constEnd())
                        curbs.insert(QPoint(x, y), qMakePair(it.value(), tl));
                }
        }
        auto has = [&](int x, int y) { return curbs.contains(QPoint(x, y)); };
        auto inside = [&](int x, int y) { return bounds.contains(x, y); };
        for (auto it = curbs.constBegin(); it != curbs.constEnd(); ++it) {
            const QPoint p = it.key();
            if (!c.region.contains(p))
                continue;
            const CurbPiece &piece = it.value().first;
            const QString layer = it.value().second->nameWithPrefix();
            if (piece.sunken)
                continue;
            const int x = p.x(), y = p.y();
            if (piece.role == QLatin1String("e")) {
                for (int dy : {-1, 1}) {
                    if (inside(x, y + dy) && !has(x, y + dy))
                        c.add({QStringLiteral("curb"), x, y, layer,
                               QStringLiteral("%1 curb run ends without a corner or sunken piece (%2 side)").arg(piece.style, dy < 0 ? L("north") : L("south")),
                               QStringLiteral("continue the curb, or end it with se/join or a sunken piece"), false});
                }
            } else if (piece.role == QLatin1String("s")) {
                for (int dx : {-1, 1}) {
                    if (inside(x + dx, y) && !has(x + dx, y))
                        c.add({QStringLiteral("curb"), x, y, layer,
                               QStringLiteral("%1 curb run ends without a corner or sunken piece (%2 side)").arg(piece.style, dx < 0 ? L("west") : L("east")),
                               QStringLiteral("continue the curb, or end it with se/join or a sunken piece"), false});
                }
            } else {
                int n = 0;
                n += has(x - 1, y) || !inside(x - 1, y);
                n += has(x + 1, y) || !inside(x + 1, y);
                n += has(x, y - 1) || !inside(x, y - 1);
                n += has(x, y + 1) || !inside(x, y + 1);
                if (n < 2)
                    c.add({QStringLiteral("curb"), x, y, layer,
                           QStringLiteral("%1 curb corner %2 does not join two curb runs").arg(piece.style, piece.role),
                           QStringLiteral("draw the missing e/s run next to the corner or use a straight piece"), false});
            }
        }
    }
}

void lintWalls(LintContext &c, const QList<LevelCells> &levels)
{
    const WallTables wt = buildWallTables();
    const QRect bounds = mapRect(c.doc);
    for (const LevelCells &lc : levels) {
        struct WallCell { bool w = false, n = false, se = false; QString wTile, nTile, wLayer, nLayer, wNW, nNW, wSE; };
        QHash<QPoint, WallCell> cells;
        const QRect scan = c.region.adjusted(-1, -1, 1, 1) & bounds;
        QList<TileLayer*> wallLayers;
        for (TileLayer *tl : lc.layers) {
            bool any = false;
            for (int y = scan.top(); y <= scan.bottom(); ++y) {
                for (int x = scan.left(); x <= scan.right(); ++x) {
                    const QString name = cellTile(tl, x, y);
                    if (name.isEmpty())
                        continue;
                    QString nw, se;
                    const int role = wallRole(wt, name, &nw, &se);
                    if (role == RoleNone)
                        continue;
                    any = true;
                    WallCell &w = cells[QPoint(x, y)];
                    if (isWestRole(role) && !w.w) { w.w = true; w.wTile = name; w.wLayer = tl->nameWithPrefix(); w.wNW = nw; w.wSE = se; }
                    if (isNorthRole(role) && !w.n) { w.n = true; w.nTile = name; w.nLayer = tl->nameWithPrefix(); w.nNW = nw; }
                    if (role == RoleSouthEast) w.se = true;
                }
            }
            if (any || layerNameHas(tl, "Wall"))
                wallLayers << tl;
        }
        auto get = [&](int x, int y) { return cells.value(QPoint(x, y)); };
        auto emptyWallLayer = [&](int x, int y, const QString &preferred) {
            for (TileLayer *tl : wallLayers)
                if (tl->nameWithPrefix() == preferred && cellTile(tl, x, y).isEmpty())
                    return preferred;
            for (TileLayer *tl : wallLayers)
                if (layerNameHas(tl, "Wall") && cellTile(tl, x, y).isEmpty())
                    return tl->nameWithPrefix();
            return QString();
        };
        if (c.wants("wall-corner")) {
            for (int y = c.region.top(); y <= c.region.bottom(); ++y) {
                for (int x = c.region.left(); x <= c.region.right(); ++x) {
                    const WallCell here = get(x, y);
                    if (here.w && !here.n && get(x + 1, y).n) {
                        const bool fix = !here.wNW.isEmpty();
                        c.add({QStringLiteral("wall-corner"), x, y, here.wLayer,
                               QStringLiteral("west wall %1 meets a north wall at its top but has no NorthWest corner").arg(here.wTile),
                               fix ? QStringLiteral("use %1 here").arg(here.wNW) : QStringLiteral("use the NorthWest piece of this wall"), fix});
                        if (fix) c.fixes.append({here.wLayer, x, y, here.wNW});
                    } else if (here.n && !here.w && get(x, y + 1).w) {
                        const bool fix = !here.nNW.isEmpty();
                        c.add({QStringLiteral("wall-corner"), x, y, here.nLayer,
                               QStringLiteral("north wall %1 meets a west wall at its left but has no NorthWest corner").arg(here.nTile),
                               fix ? QStringLiteral("use %1 here").arg(here.nNW) : QStringLiteral("use the NorthWest piece of this wall"), fix});
                        if (fix) c.fixes.append({here.nLayer, x, y, here.nNW});
                    }
                    if (!here.w && !here.n && !here.se) {
                        const WallCell up = get(x, y - 1), left = get(x - 1, y);
                        if (up.w && left.n) {
                            const QString layer = emptyWallLayer(x, y, up.wLayer);
                            const bool fix = !up.wSE.isEmpty() && !layer.isEmpty();
                            c.add({QStringLiteral("wall-corner"), x, y, layer.isEmpty() ? up.wLayer : layer,
                                   QStringLiteral("walls meet at the south-east corner without a SouthEast pillar"),
                                   up.wSE.isEmpty() ? QStringLiteral("place the SouthEast piece of the wall")
                                                    : QStringLiteral("place %1 here").arg(up.wSE), fix});
                            if (fix) c.fixes.append({layer, x, y, up.wSE});
                        }
                    }
                }
            }
        }
        if (c.wants("opening-outside-wall")) {
            for (TileLayer *tl : lc.layers) {
                for (int y = c.region.top(); y <= c.region.bottom(); ++y) {
                    for (int x = c.region.left(); x <= c.region.right(); ++x) {
                        const QString name = cellTile(tl, x, y);
                        if (name.isEmpty())
                            continue;
                        QChar side;
                        QString kind;
                        if (wt.doorSide.contains(name)) { side = wt.doorSide.value(name); kind = QStringLiteral("door"); }
                        else if (wt.windowSide.contains(name)) { side = wt.windowSide.value(name); kind = QStringLiteral("window"); }
                        else continue;
                        const WallCell w = get(x, y);
                        bool ok = side == QLatin1Char('W') ? w.w : w.n;
                        if (!ok) {
                            for (TileLayer *other : lc.layers) {
                                const QString o = cellTile(other, x, y);
                                if (wt.frameSide.value(o) == side) { ok = true; break; }
                            }
                        }
                        if (ok)
                            continue;
                        c.add({QStringLiteral("opening-outside-wall"), x, y, tl->nameWithPrefix(),
                               QStringLiteral("%1 %2 faces %3 but there is no %3 wall at this tile").arg(kind, name, side == QLatin1Char('W') ? L("west") : L("north")),
                               QStringLiteral("add a %1%2 frame piece in a Walls layer or move the %3").arg(side == QLatin1Char('W') ? L("West") : L("North"), kind == L("door") ? L("Door") : L("Window"), kind), false});
                    }
                }
            }
        }
    }
}

void lintTraffic(LintContext &c, const QList<LevelCells> &levels)
{
    const QStringList lines = optionList(c.options, "lines", QStringList() << QStringLiteral("street_trafficlines"));
    const QStringList asphalt = optionList(c.options, "asphalt", QStringList() << QStringLiteral("floors_exterior_street") << QStringLiteral("blends_street"));
    const int roadWidth = c.options.value(L("roadWidth")).toInt(12);
    const QRect bounds = mapRect(c.doc);
    for (const LevelCells &lc : levels) {
        if (!lc.floor)
            continue;
        auto isAsphalt = [&](int x, int y) {
            if (!bounds.contains(x, y))
                return false;
            if (startsWithAny(cellTile(lc.floor, x, y), asphalt))
                return true;
            for (TileLayer *tl : lc.layers)
                if (layerNameHas(tl, "FloorOverlay") && startsWithAny(cellTile(tl, x, y), asphalt))
                    return true;
            return false;
        };
        auto run = [&](int x, int y, int dx, int dy) {
            int n = 1;
            for (int i = 1; i < 64 && isAsphalt(x + dx * i, y + dy * i); ++i) ++n;
            for (int i = 1; i < 64 && isAsphalt(x - dx * i, y - dy * i); ++i) ++n;
            return n;
        };
        for (TileLayer *tl : lc.layers) {
            for (int y = c.region.top(); y <= c.region.bottom(); ++y) {
                for (int x = c.region.left(); x <= c.region.right(); ++x) {
                    const QString name = cellTile(tl, x, y);
                    if (name.isEmpty() || !startsWithAny(name, lines))
                        continue;
                    if (!isAsphalt(x, y)) {
                        c.add({QStringLiteral("traffic-line"), x, y, tl->nameWithPrefix(),
                               QStringLiteral("traffic line %1 is not on asphalt").arg(name),
                               QStringLiteral("erase it or paint asphalt under it"), true});
                        c.fixes.append({tl->nameWithPrefix(), x, y, QString()});
                    } else if (run(x, y, 1, 0) > roadWidth && run(x, y, 0, 1) > roadWidth) {
                        c.add({QStringLiteral("traffic-line"), x, y, tl->nameWithPrefix(),
                               QStringLiteral("traffic line %1 crosses an intersection").arg(name),
                               QStringLiteral("stop the line before the crossing"), true});
                        c.fixes.append({tl->nameWithPrefix(), x, y, QString()});
                    }
                }
            }
        }
    }
}

void lintLayers(LintContext &c, const QList<LevelCells> &levels)
{
    const WallTables wt = buildWallTables();
    for (const LevelCells &lc : levels) {
        for (TileLayer *tl : lc.layers) {
            for (int y = c.region.top(); y <= c.region.bottom(); ++y) {
                for (int x = c.region.left(); x <= c.region.right(); ++x) {
                    const QString name = cellTile(tl, x, y);
                    if (name.isEmpty())
                        continue;
                    QStringList targets;
                    QString what;
                    const bool wall = wallRole(wt, name) != RoleNone;
                    if (wall && !layerNameHas(tl, "Wall")) {
                        what = QStringLiteral("wall");
                        targets << QStringLiteral("Walls") << QStringLiteral("Walls2");
                    } else if (!wall && name.startsWith(QLatin1String("floors_")) && !layerNameHas(tl, "Floor")) {
                        what = QStringLiteral("floor");
                        targets << QStringLiteral("Floor") << QStringLiteral("FloorOverlay");
                    } else if (name.startsWith(QLatin1String("blends_")) && !layerNameHas(tl, "Floor")) {
                        what = QStringLiteral("blend");
                        for (int i = 1; i <= 6; ++i)
                            targets << (i == 1 ? QStringLiteral("FloorOverlay") : QStringLiteral("FloorOverlay%1").arg(i));
                    } else {
                        continue;
                    }
                    QString dest;
                    for (const QString &t : targets) {
                        TileLayer *d = findTileLayerAt(lc, t);
                        if (d && cellTile(d, x, y).isEmpty()) { dest = d->nameWithPrefix(); break; }
                    }
                    c.add({QStringLiteral("wrong-layer"), x, y, tl->nameWithPrefix(),
                           QStringLiteral("%1 tile %2 is in %3").arg(what, name, tl->nameWithPrefix()),
                           dest.isEmpty() ? QStringLiteral("move it to a %1_%2 layer").arg(lc.level).arg(targets.first())
                                          : QStringLiteral("move it to %1").arg(dest), !dest.isEmpty()});
                    if (!dest.isEmpty()) {
                        c.fixes.append({tl->nameWithPrefix(), x, y, QString()});
                        c.fixes.append({dest, x, y, name});
                    }
                }
            }
        }
    }
}

void lintCellBorder(LintContext &c)
{
    WorldCell *cell = WorldEd::WorldEdMgr::instance()->cellForMap(c.doc->fileName());
    if (!cell)
        return;
    const QStringList layers = optionList(c.options, "borderLayers", QStringList() << QStringLiteral("0_Floor"));
    Map *map = c.doc->map();
    const int w = map->width(), h = map->height();
    struct Side { int dx, dy; const char *name; };
    const Side sides[] = {{1, 0, "east"}, {-1, 0, "west"}, {0, 1, "south"}, {0, -1, "north"}};
    for (const Side &s : sides) {
        WorldCell *other = cell->world()->cellAt(cell->x() + s.dx, cell->y() + s.dy);
        if (!other || other->mapFilePath().isEmpty() || !QFileInfo::exists(other->mapFilePath()))
            continue;
        MapInfo *info = MapManager::instance()->loadMap(other->mapFilePath(), QString(), false);
        if (!info || !info->map())
            continue;
        Map *om = info->map();
        for (const QString &ln : layers) {
            const int a = findLayer(map, ln, Layer::TileLayerType);
            const int b = findLayer(om, ln, Layer::TileLayerType);
            if (a < 0 || b < 0)
                continue;
            TileLayer *mine = map->layerAt(a)->asTileLayer();
            TileLayer *theirs = om->layerAt(b)->asTileLayer();
            const int n = s.dx ? h : w;
            for (int i = 0; i < n; ++i) {
                int x, y, ox, oy;
                if (s.dx) { x = s.dx > 0 ? w - 1 : 0; y = i; ox = s.dx > 0 ? 0 : om->width() - 1; oy = i; }
                else { x = i; y = s.dy > 0 ? h - 1 : 0; ox = i; oy = s.dy > 0 ? 0 : om->height() - 1; }
                if (!c.region.contains(x, y))
                    continue;
                const QString t1 = cellTile(mine, x, y), t2 = cellTile(theirs, ox, oy);
                QString s1, s2;
                int i1 = 0, i2 = 0;
                splitTileName(t1, s1, i1);
                splitTileName(t2, s2, i2);
                if (s1 == s2)
                    continue;
                c.add({QStringLiteral("cell-border"), x, y, mine->nameWithPrefix(),
                       QStringLiteral("%1 edge: %2 here, %3 in cell %4,%5").arg(L(s.name), t1.isEmpty() ? L("nothing") : t1,
                                                                              t2.isEmpty() ? L("nothing") : t2)
                           .arg(other->x()).arg(other->y()),
                       QStringLiteral("match the terrain across the cell border"), false});
            }
        }
    }
}


QJsonArray checkMapDocument(MapDocument *doc)
{
    QJsonArray issues;
    auto issue = [&issues](const QString &detail, int x, int y, int z) {
        QJsonObject o;
        o.insert(L("message"), detail);
        o.insert(L("x"), x);
        o.insert(L("y"), y);
        o.insert(L("level"), z);
        issues.append(o);
    };
    MapComposite *mc = doc->mapComposite();
    Map *map = mc->map();
    if (mc->bmpBlender())
        mc->bmpBlender()->flush(QRect(0, 0, map->width() - 1, map->height() - 1));
    RearrangeTiles::instance()->readTxtIfNeeded();
    for (int level = 0; level < mc->layerGroupCount(); level++)
        mc->tileLayersForLevel(level)->prepareDrawing2();
    auto isBlendsNaturalSolid = [](const QVector<const Cell*> &cells) {
        for (const Cell *cell : cells) {
            if (!cell->isEmpty() && cell->tile->tileset()->name().startsWith(QLatin1String("blends_natural"))) {
                const int id = cell->tile->id();
                if ((((id % 8) == 0) || ((id % 8) >= 5)) && (id / 8 % 2 == 0))
                    return true;
            }
        }
        return false;
    };
    QVector<const Cell*> cells;
    OrderedCellsTemporaries vars;
    const int numLevels = mc->layerGroupCount();
    for (int level = numLevels - 1; level >= 0; --level) {
        CompositeLayerGroup *lg = mc->tileLayersForLevel(level);
        int oldGrass = 0;
        for (int y = 0; y < map->height(); y++) {
            for (int x = 0; x < map->width(); x++) {
                cells.clear();
                if (!lg->orderedCellsAt2(QPoint(x, y), vars, cells))
                    continue;
                for (const Cell *cell : cells) {
                    if (cell->isEmpty())
                        continue;
                    const QString tsName = cell->tile->tileset()->name();
                    const int id = cell->tile->id();
                    if (cell->tile->image().isNull() && !cell->tile->hasResolvedSource()) {
                        issue(QStringLiteral("missing tile source"), x, y, level);
                    } else if (cell->tile->image().isNull() && !cell->tile->properties().contains(QLatin1String("invisible"))) {
                        issue(QStringLiteral("transparent tile without invisible property"), x, y, level);
                    } else if (tsName == QLatin1String("vegetation_groundcover_01")) {
                        if (id < 6 || (id >= 44 && id <= 46)) {
                            if (oldGrass < 10) {
                                issue(QStringLiteral("old grass tile, fix with replace_vegetation_groundcover.lua"), x, y, level);
                                oldGrass++;
                            }
                        } else if (id >= 18 && id <= 23) {
                            for (const Cell *cell2 : cells) {
                                if (cell2 != cell && !cell2->isEmpty() && cell2->tile->tileset()->name().startsWith(QLatin1String("vegetation_trees_01"))) {
                                    issue(QStringLiteral("tree and plant on the same square, fix with fix_tree_and_plant.lua"), x, y, level);
                                    break;
                                }
                            }
                            for (const Cell *cell2 : cells) {
                                if (cell2 != cell && !cell2->isEmpty() && cell2->tile->tileset()->name() == QLatin1String("vegetation_groundcover_01")
                                        && cell2->tile->id() >= 18 && cell2->tile->id() <= 23) {
                                    issue(QStringLiteral("two plants on the same square"), x, y, level);
                                    break;
                                }
                                if (cell2 != cell && !cell2->isEmpty() && cell2->tile->tileset()->name() == QLatin1String("vegetation_foliage_01")) {
                                    issue(QStringLiteral("two plants on the same square"), x, y, level);
                                    break;
                                }
                            }
                            if (!isBlendsNaturalSolid(cells))
                                issue(QStringLiteral("vegetation_groundcover plant must be on blends_natural"), x, y, level);
                        }
                    } else if (tsName == QLatin1String("vegetation_foliage_01")) {
                        for (const Cell *cell2 : cells) {
                            if (cell2 != cell && !cell2->isEmpty() && cell2->tile->tileset()->name() == QLatin1String("vegetation_groundcover_01")
                                    && cell2->tile->id() >= 16 && cell2->tile->id() <= 17) {
                                issue(QStringLiteral("bush and plant on the same square"), x, y, level);
                                break;
                            }
                        }
                        for (const Cell *cell2 : cells) {
                            if (cell2 == cell)
                                break;
                            if (!cell2->isEmpty() && cell2->tile->tileset()->name() == QLatin1String("vegetation_foliage_01")) {
                                issue(QStringLiteral("two bushes on the same square"), x, y, level);
                                break;
                            }
                        }
                        for (const Cell *cell2 : cells) {
                            if (cell2 != cell && !cell2->isEmpty() && cell2->tile->tileset()->name().startsWith(QLatin1String("vegetation_trees_01"))) {
                                issue(QStringLiteral("tree and bush on the same square"), x, y, level);
                                break;
                            }
                        }
                        if (!isBlendsNaturalSolid(cells))
                            issue(QStringLiteral("vegetation_foliage must be on blends_natural"), x, y, level);
                    } else if (RearrangeTiles::instance()->isRearranged(cell->tile)) {
                        issue(QStringLiteral("Rearranged tile (%1)").arg(tileNameOf(cell->tile)), x, y, level);
                    }
                }
            }
        }
    }
    return issues;
}


QImage renderMapImage(MapDocument *doc, int onlyLevel, qreal scale, bool drawLots, bool drawObjects,
                      bool drawNoRender, bool visibleOnly, const QRect &tileRect)
{
    MapComposite *mapComposite = doc->mapComposite();
    mapComposite->saveVisibility();
    mapComposite->saveOpacity();
    if (!drawLots)
        for (MapComposite *lot : mapComposite->subMaps())
            lot->setVisible(false);
    for (CompositeLayerGroup *layerGroup : mapComposite->sortedLayerGroups()) {
        for (TileLayer *tl : layerGroup->layers()) {
            bool isVisible = !visibleOnly || (layerGroup->isVisible() && layerGroup->isLayerVisible(tl));
            if (!drawNoRender && tl->name().contains(QLatin1String("NoRender")))
                isVisible = false;
            if (onlyLevel != INT_MIN && layerGroup->level() != onlyLevel)
                isVisible = false;
            layerGroup->setLayerVisibility(tl, isVisible);
            layerGroup->setLayerOpacity(tl, 1.0);
        }
        layerGroup->synch();
    }
    MapRenderer *renderer = doc->renderer();
    const int savedMaxLevel = renderer->maxLevel();
    int maxLevel = 0;
    for (CompositeLayerGroup *layerGroup : mapComposite->sortedLayerGroups())
        if (!layerGroup->bounds().isEmpty())
            maxLevel = layerGroup->level();
    if (onlyLevel != INT_MIN)
        maxLevel = qMax(maxLevel, onlyLevel);
    renderer->setMaxLevel(maxLevel);

    QRectF sceneRect = mapComposite->boundingRect(renderer);
    if (!tileRect.isEmpty()) {
        QRectF r;
        const int lo = onlyLevel != INT_MIN ? onlyLevel : 0, hi = onlyLevel != INT_MIN ? onlyLevel : maxLevel;
        for (int lv = lo; lv <= hi; ++lv)
            r |= QRectF(renderer->boundingRect(tileRect, lv));
        const int tall = (128 - 32) * (renderer->is2x() ? 2 : 1);
        sceneRect = r.adjusted(0, -tall, 0, 0);
    }
    QSize size = (sceneRect.size() * scale).toSize();
    QImage image;
    const bool tooBig = size.width() < 1 || size.height() < 1 || qint64(size.width()) * size.height() > qint64(16384) * 16384;
    if (!tooBig) {
        image = QImage(size, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        if (scale != qreal(1)) {
            painter.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);
            painter.setTransform(QTransform::fromScale(scale, scale));
        }
        painter.translate(-sceneRect.left(), -sceneRect.top());
        OrderedCellsTemporaries vars;
        for (const MapComposite::ZOrderItem &zo : mapComposite->zOrder()) {
            if (zo.group) {
                if (visibleOnly && !zo.group->isVisible())
                    continue;
                if (onlyLevel != INT_MIN && zo.group->level() != onlyLevel)
                    continue;
                renderer->drawTileLayerGroup(&painter, zo.group, QRectF(), reinterpret_cast<ZTileLayerGroupRenderData*>(&vars));
            } else if (TileLayer *tl = zo.layer->asTileLayer()) {
                if ((visibleOnly && !tl->isVisible()) || tl->name().contains(QLatin1String("NoRender")))
                    continue;
                if (onlyLevel != INT_MIN && tl->level() != onlyLevel)
                    continue;
                renderer->drawTileLayer(&painter, tl);
            } else if (ObjectGroup *objGroup = zo.layer->asObjectGroup()) {
                if (!drawObjects || (visibleOnly && !objGroup->isVisible()))
                    continue;
                if (onlyLevel != INT_MIN && objGroup->level() != onlyLevel)
                    continue;
                for (const MapObject *object : objGroup->objects())
                    renderer->drawMapObject(&painter, object, MapObjectItem::objectColor(object));
            } else if (ImageLayer *imageLayer = zo.layer->asImageLayer()) {
                if (visibleOnly && !imageLayer->isVisible())
                    continue;
                renderer->drawImageLayer(&painter, imageLayer);
            }
        }
    }
    mapComposite->restoreVisibility();
    mapComposite->restoreOpacity();
    renderer->setMaxLevel(savedMaxLevel);
    for (CompositeLayerGroup *layerGroup : mapComposite->sortedLayerGroups())
        layerGroup->synch();
    if (tooBig)
        throw Error(InvalidParams, QStringLiteral("Image would be %1x%2 pixels; lower scale").arg(size.width()).arg(size.height()));
    return image;
}


QJsonObject objectJson(ObjectGroup *og, int index, MapObject *o)
{
    QJsonObject j;
    j.insert(L("group"), og->nameWithPrefix());
    j.insert(L("index"), index);
    j.insert(L("level"), og->level());
    j.insert(L("name"), o->name());
    j.insert(L("type"), o->type());
    j.insert(L("shape"), o->shape() == MapObject::Polygon ? L("polygon") : o->shape() == MapObject::Polyline ? L("polyline") : L("rect"));
    j.insert(L("x"), o->x());
    j.insert(L("y"), o->y());
    j.insert(L("w"), o->width());
    j.insert(L("h"), o->height());
    if (o->shape() != MapObject::Rectangle) {
        QJsonArray pts;
        for (const QPointF &pt : o->polygon()) {
            QJsonArray a;
            a.append(o->x() + pt.x());
            a.append(o->y() + pt.y());
            pts.append(a);
        }
        j.insert(L("points"), pts);
    }
    if (!o->properties().isEmpty())
        j.insert(L("props"), propertiesJson(o->properties()));
    return j;
}

QPolygonF pointsParam(const QJsonValue &v)
{
    QPolygonF poly;
    for (const QJsonValue &e : v.toArray()) {
        if (e.isArray()) {
            const QJsonArray a = e.toArray();
            poly << QPointF(a.at(0).toDouble(), a.at(1).toDouble());
        } else {
            const QJsonObject o = e.toObject();
            poly << QPointF(o.value(L("x")).toDouble(), o.value(L("y")).toDouble());
        }
    }
    return poly;
}

MapObject *requireObject(MapDocument *doc, const QJsonObject &p, ObjectGroup **groupOut, int *indexOut)
{
    ObjectGroup *og = requireObjectGroup(doc, stringParam(p, "group"));
    int index = -1;
    if (p.contains(L("index"))) {
        index = intParam(p, "index");
        if (index < 0 || index >= og->objects().size())
            throw Error(NotFound, QStringLiteral("%1 has no object %2 (%3 objects)").arg(og->nameWithPrefix()).arg(index).arg(og->objects().size()));
    } else if (p.contains(L("name"))) {
        const QString name = stringParam(p, "name");
        for (int i = 0; i < og->objects().size(); ++i)
            if (og->objects().at(i)->name() == name) { index = i; break; }
        if (index < 0) {
            QStringList names;
            for (MapObject *o : og->objects()) names << o->name();
            const QStringList hints = suggestions(name, names);
            throw Error(NotFound, QStringLiteral("No object named %1 in %2%3").arg(name, og->nameWithPrefix(), didYouMean(hints)), suggestionData(hints));
        }
    } else {
        throw Error(InvalidParams, QStringLiteral("Give index or name of the object"));
    }
    if (groupOut) *groupOut = og;
    if (indexOut) *indexOut = index;
    return og->objects().at(index);
}

ObjectGroup *ensureObjectGroup(MapDocument *doc, const QString &nameWithPrefix, bool create, bool dryRun, bool *created, const QColor &color = QColor())
{
    const int index = findLayer(doc->map(), nameWithPrefix, Layer::ObjectGroupType);
    if (index >= 0)
        return doc->map()->layerAt(index)->asObjectGroup();
    if (findLayer(doc->map(), nameWithPrefix) >= 0)
        throw Error(InvalidParams, QStringLiteral("%1 exists but is not an object group").arg(nameWithPrefix));
    if (!create)
        throw Error(NotFound, QStringLiteral("Object group %1 not found").arg(nameWithPrefix));
    int level = 0;
    if (!MapLevel::levelForLayer(nameWithPrefix, &level))
        throw Error(InvalidParams, QStringLiteral("Group name %1 needs a level prefix, e.g. 0_%1").arg(nameWithPrefix));
    if (created) *created = true;
    if (dryRun)
        return nullptr;
    ObjectGroup *og = new ObjectGroup(MapLevel::layerNameWithoutPrefix(nameWithPrefix), 0, 0, doc->map()->width(), doc->map()->height());
    og->setLevel(level);
    if (color.isValid())
        og->setColor(color);
    doc->undoStack()->push(new AddLayer(doc, insertIndexForLevel(doc->map(), level), og));
    return og;
}

QList<ObjectGroup*> roomDefGroups(Map *map, int level)
{
    QList<ObjectGroup*> out;
    for (ObjectGroup *og : map->objectGroups())
        if (og->name() == QLatin1String("RoomDefs") && (level == INT_MIN || og->level() == level))
            out << og;
    return out;
}

QList<QRect> cleanupRegion(const QRegion &region)
{
    QVector<QRect> rects(region.begin(), region.end());
    for (int i = 0; i < rects.size(); i++) {
        QRect r = rects[i];
        if (!r.isValid()) continue;
        for (int j = 0; j < rects.size(); j++) {
            if (i == j) continue;
            QRect r2 = rects.at(j);
            if (!r2.isValid()) continue;
            if (r2.left() == r.left() && r2.right() == r.right()) {
                if (r.bottom() + 1 == r2.top()) {
                    r.setBottom(r2.bottom());
                    rects[j] = QRect();
                } else if (r.top() == r2.bottom() + 1) {
                    r.setTop(r2.top());
                    rects[j] = QRect();
                }
            }
        }
        rects[i] = r;
    }
    QList<QRect> ret;
    for (const QRect &r : rects)
        if (r.isValid())
            ret += r;
    return ret;
}

QString freeRoomName(ObjectGroup *og, bool multi)
{
    QStringList taken;
    if (og)
        for (MapObject *o : og->objects())
            taken += o->name();
    for (int id = 1;; ++id) {
        const QString a = QStringLiteral("room%1%2").arg(id).arg(multi ? L("#") : QString());
        const QString b = QStringLiteral("room%1%2").arg(id).arg(multi ? QString() : L("#"));
        if (!taken.contains(a) && !taken.contains(b))
            return a;
    }
}

QList<QRect> rectsParam(const QJsonObject &p)
{
    QList<QRect> rects;
    for (const QJsonValue &v : p.value(L("rects")).toArray())
        rects << rectFrom(v.toObject(), QRect());
    if (p.value(L("rect")).isObject())
        rects << rectFrom(p.value(L("rect")).toObject(), QRect());
    else if (p.contains(L("x")) && p.contains(L("w")))
        rects << rectFrom(p, QRect());
    return rects;
}

QJsonObject roomDefJson(ObjectGroup *og, int index, MapObject *o)
{
    QJsonObject j;
    j.insert(L("level"), og->level());
    j.insert(L("index"), index);
    j.insert(L("name"), o->name());
    j.insert(L("type"), o->type());
    j.insert(L("x"), int(o->x()));
    j.insert(L("y"), int(o->y()));
    j.insert(L("w"), int(o->width()));
    j.insert(L("h"), int(o->height()));
    return j;
}

QList<QPair<ObjectGroup*, MapObject*>> lotObjects(Map *map)
{
    QList<QPair<ObjectGroup*, MapObject*>> out;
    for (ObjectGroup *og : map->objectGroups())
        for (MapObject *o : og->objects())
            if (o->name() == QLatin1String("lot") && !o->type().isEmpty())
                out << qMakePair(og, o);
    return out;
}


void registerLayerMethods(Server *s)
{
    s->addMethod(L("layer.remove"), L("Remove a layer (tile or object). One undo step."), true,
                 schemaObject(props({{"name", T("string", "Layer name with level prefix, e.g. 0_Furniture2")}}), req({"name"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int index = requireLayerIndex(doc, stringParam(p, "name"));
        Layer *layer = doc->map()->layerAt(index);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("remove layer %1 (index %2)").arg(layer->nameWithPrefix()).arg(index));
        const QString name = layer->nameWithPrefix();
        doc->undoStack()->push(new RemoveLayer(doc, index));
        QJsonObject r = okObject();
        r.insert(L("removed"), name);
        return r;
    });

    s->addMethod(L("layer.rename"), L("Rename a layer; the level prefix stays. One undo step."), true,
                 schemaObject(props({{"name", T("string")}, {"newName", T("string", "New name, with or without the same level prefix")}}),
                              req({"name", "newName"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int index = requireLayerIndex(doc, stringParam(p, "name"));
        Layer *layer = doc->map()->layerAt(index);
        QString base = stringParam(p, "newName").trimmed();
        int level = 0;
        if (MapLevel::levelForLayer(base, &level)) {
            if (level != layer->level())
                throw Error(InvalidParams, QStringLiteral("Renaming cannot change the level (%1 is on level %2)").arg(layer->nameWithPrefix()).arg(layer->level()));
            base = MapLevel::layerNameWithoutPrefix(base);
        }
        if (base.isEmpty())
            throw Error(InvalidParams, QStringLiteral("newName is empty"));
        const QString full = QStringLiteral("%1_%2").arg(layer->level()).arg(base);
        const int other = findLayer(doc->map(), full);
        if (other >= 0 && other != index && doc->map()->layerAt(other)->nameWithPrefix() == full)
            throw Error(InvalidParams, QStringLiteral("A layer named %1 already exists").arg(full));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("rename %1 to %2").arg(layer->nameWithPrefix(), full));
        doc->undoStack()->push(new RenameLayer(doc, index, base));
        QJsonObject r = okObject();
        r.insert(L("name"), full);
        return r;
    });

    s->addMethod(L("layer.visible"), L("Show or hide layers in the editor (view state; TileZed has no undo for this)."), false,
                 schemaObject(props({{"name", T("string")}, {"names", stringArray("Several layers")},
                                     {"visible", T("boolean")}}), req({"visible"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QStringList names = stringList(p.value(L("names")));
        if (p.contains(L("name")))
            names << stringParam(p, "name");
        if (names.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Give name or names"));
        const bool visible = boolParam(p, "visible", true);
        QList<int> indexes;
        for (const QString &n : names)
            indexes << requireLayerIndex(doc, n);
        QJsonArray changed;
        for (int i : indexes) {
            changed.append(doc->map()->layerAt(i)->nameWithPrefix());
            if (!ctx.dryRun)
                doc->setLayerVisible(i, visible);
        }
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("layers"), changed);
        r.insert(L("visible"), visible);
        return r;
    });

    s->addMethod(L("layer.move"), L("Move a layer up or down in the layer stack (draw order). One undo step."), true,
                 schemaObject(props({{"name", T("string")},
                                     {"direction", T("string", "up (drawn later) or down")},
                                     {"steps", T("integer", "Default 1")},
                                     {"crossLevels", T("boolean", "Allow moving into the next level, as TileZed does; default false")}}),
                              req({"name", "direction"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Map *map = doc->map();
        const int index = requireLayerIndex(doc, stringParam(p, "name"));
        const QString dir = stringParam(p, "direction").toLower();
        if (dir != L("up") && dir != L("down"))
            throw Error(InvalidParams, QStringLiteral("direction must be up or down"));
        const bool up = dir == L("up");
        const int steps = intParam(p, "steps", 1);
        if (steps < 1 || steps > 1000)
            throw Error(InvalidParams, QStringLiteral("steps must be 1..1000"));
        const bool cross = boolParam(p, "crossLevels", false);
        Layer *layer = map->layerAt(index);
        int idx = index;
        const QList<Layer*> layers = map->layers();
        for (int i = 0; i < steps; ++i) {
            const int next = up ? idx + 1 : idx - 1;
            const bool boundary = next < 0 || next >= layers.size() || layers.at(next)->level() != layer->level();
            if (boundary && !cross)
                throw Error(OutOfBounds, QStringLiteral("%1 cannot move %2 %3 step(s) inside level %4 (stops after %5)")
                            .arg(layer->nameWithPrefix(), dir).arg(steps).arg(layer->level()).arg(i));
            if (next < 0 || next >= layers.size())
                throw Error(OutOfBounds, QStringLiteral("%1 is already at the %2 of the stack").arg(layer->nameWithPrefix(), up ? L("top") : L("bottom")));
            idx = next;
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("move %1 %2 by %3").arg(layer->nameWithPrefix(), dir).arg(steps));
        for (int i = 0; i < steps; ++i) {
            const int cur = map->layers().indexOf(layer);
            doc->undoStack()->push(new MoveLayer(doc, cur, up ? MoveLayer::Up : MoveLayer::Down));
        }
        QJsonObject r;
        r.insert(L("name"), layer->nameWithPrefix());
        r.insert(L("index"), map->layers().indexOf(layer));
        r.insert(L("level"), layer->level());
        return r;
    });
}

void registerTilesetMethods(Server *s)
{
    s->addMethod(L("tileset.list"), L("Tilesets of the active map with how many cells use each."), false,
                 schemaObject(props({{"usedOnly", T("boolean")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Map *map = doc->map();
        QHash<Tileset*, int> used;
        for (TileLayer *tl : map->tileLayers())
            for (int y = 0; y < tl->height(); ++y)
                for (int x = 0; x < tl->width(); ++x) {
                    const Cell &c = tl->cellAt(x, y);
                    if (!c.isEmpty())
                        used[c.tile->tileset()] += 1;
                }
        const bool usedOnly = boolParam(p, "usedOnly", false);
        QJsonArray list;
        for (Tileset *ts : map->tilesets()) {
            if (usedOnly && !used.value(ts))
                continue;
            QJsonObject o;
            o.insert(L("name"), ts->name());
            o.insert(L("tileCount"), ts->tileCount());
            o.insert(L("missing"), ts->isMissing());
            o.insert(L("inCatalog"), TileMetaInfoMgr::instance()->tileset(ts->name()) != nullptr);
            o.insert(L("image"), QDir::toNativeSeparators(ts->imageSource()));
            o.insert(L("usedCells"), used.value(ts));
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("tilesets"), list);
        r.insert(L("count"), list.size());
        return r;
    });

    s->addMethod(L("tileset.add"), L("Add tilesets from the Tilesets.txt catalog to the active map. One undo step."), true,
                 schemaObject(props({{"name", T("string", "e.g. floors_exterior_street_01")}, {"names", stringArray("Several tilesets")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QStringList names = stringList(p.value(L("names")));
        if (p.contains(L("name")))
            names << stringParam(p, "name");
        if (names.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Give name or names"));
        QList<Tileset*> sources;
        QJsonArray already, added;
        for (const QString &n : names) {
            if (mapTileset(doc->map(), n)) {
                already.append(n);
                continue;
            }
            Tileset *src = TileMetaInfoMgr::instance()->tileset(n);
            if (!src) {
                const QStringList hints = suggestions(n, catalogNames());
                throw Error(NotFound, QStringLiteral("Tileset %1 is not in Tilesets.txt%2").arg(n, didYouMean(hints)), suggestionData(hints));
            }
            sources << src;
            added.append(src->name());
        }
        if (!ctx.dryRun && !sources.isEmpty()) {
            TileMetaInfoMgr::instance()->loadTilesets(sources);
            TilesetManager::instance()->waitForTilesets(sources);
            for (Tileset *src : sources)
                doc->undoStack()->push(new AddTileset(doc, src->clone()));
        }
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("added"), added);
        r.insert(L("alreadyInMap"), already);
        return r;
    });

    s->addMethod(L("tiles.missing"), L("Tile sheets that Tilesets.txt or the map asks for but that are not loaded, with the expected image paths."), false,
                 QJsonObject(), [](const QJsonObject &, Context &) -> QJsonValue {
        Preferences *prefs = Preferences::instance();
        const QString dir1 = prefs->tilesDirectory(), dir2 = prefs->tiles2xDirectory();
        auto expected = [&](const QString &name) {
            QJsonObject o;
            o.insert(L("1x"), QDir::toNativeSeparators(QDir(dir1).filePath(name + L(".png"))));
            o.insert(L("2x"), QDir::toNativeSeparators(QDir(dir2).filePath(name + L(".png"))));
            return o;
        };
        QJsonArray catalog;
        for (Tileset *ts : TileMetaInfoMgr::instance()->tilesets()) {
            if (!ts->isMissing())
                continue;
            QJsonObject o;
            o.insert(L("name"), ts->name());
            o.insert(L("expected"), expected(ts->name()));
            if (!ts->imageSource().isEmpty())
                o.insert(L("imageSource"), QDir::toNativeSeparators(ts->imageSource()));
            catalog.append(o);
        }
        QJsonArray inMap;
        if (MapDocument *doc = docs()->currentDocument()) {
            for (Tileset *ts : doc->map()->missingTilesets()) {
                QJsonObject o;
                o.insert(L("name"), ts->name());
                o.insert(L("used"), doc->map()->isTilesetUsed(ts));
                o.insert(L("expected"), expected(ts->name()));
                inMap.append(o);
            }
        }
        QJsonObject r;
        r.insert(L("tilesDirectory"), QDir::toNativeSeparators(dir1));
        r.insert(L("tiles2xDirectory"), QDir::toNativeSeparators(dir2));
        r.insert(L("tilesetsTxt"), QDir::toNativeSeparators(TileMetaInfoMgr::instance()->txtPath()));
        r.insert(L("catalogMissing"), catalog);
        r.insert(L("catalogCount"), TileMetaInfoMgr::instance()->tilesets().size());
        r.insert(L("mapMissing"), inMap);
        return r;
    });

    s->addMethod(L("tileset.removeMissing"), L("Remove tilesets whose images are missing from the active map (Remove Missing Tilesets). One undo step."), true,
                 schemaObject(props({{"unusedOnly", T("boolean", "Keep missing tilesets that cells still use; default false like the menu")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Map *map = doc->map();
        const bool unusedOnly = boolParam(p, "unusedOnly", false);
        QList<Tileset*> list;
        for (Tileset *ts : map->missingTilesets())
            if (!unusedOnly || !map->isTilesetUsed(ts))
                list << ts;
        QJsonArray names;
        for (Tileset *ts : list)
            names.append(ts->name());
        if (!ctx.dryRun)
            for (Tileset *ts : list)
                doc->undoStack()->push(new RemoveTileset(doc, map->indexOfTileset(ts), ts));
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("removed"), names);
        return r;
    });
}

void registerTileMethods(Server *s)
{
    s->addMethod(L("tile.search"), L("Find tiles by name among the loaded tilesets (substring, * wildcard or regex). Suggests close names when nothing matches."), false,
                 schemaObject(props({{"query", T("string")}, {"limit", T("integer", "Default 50, max 2000")},
                                     {"regex", T("boolean", "Treat query as a regular expression")},
                                     {"tileset", T("string", "Only this tileset")}}), req({"query"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const QString query = stringParam(p, "query");
        const int limit = qBound(1, intParam(p, "limit", 50), 2000);
        QRegularExpression re;
        const bool regex = boolParam(p, "regex", false);
        if (regex)
            re = QRegularExpression(query, QRegularExpression::CaseInsensitiveOption);
        else if (query.contains(QLatin1Char('*')) || query.contains(QLatin1Char('?')))
            re = QRegularExpression(QRegularExpression::wildcardToRegularExpression(query), QRegularExpression::CaseInsensitiveOption);
        if (re.pattern().size() && !re.isValid())
            throw Error(InvalidParams, QStringLiteral("Bad regular expression: %1").arg(re.errorString()));
        const bool useRe = !re.pattern().isEmpty();
        auto matches = [&](const QString &name) {
            if (useRe)
                return re.match(name).hasMatch();
            return name.contains(query, Qt::CaseInsensitive);
        };
        MapDocument *doc = docs()->currentDocument();
        QList<Tileset*> sets = TileMetaInfoMgr::instance()->tilesets();
        QSet<QString> seen;
        for (Tileset *ts : sets)
            seen.insert(ts->name());
        if (doc)
            for (Tileset *ts : doc->map()->tilesets())
                if (!seen.contains(ts->name())) { sets << ts; seen.insert(ts->name()); }
        const QString only = p.value(L("tileset")).toString();
        QJsonArray results;
        int total = 0;
        for (Tileset *ts : sets) {
            if (!only.isEmpty() && ts->name() != only)
                continue;
            const bool setMatch = matches(ts->name());
            for (int i = 0; i < ts->tileCount(); ++i) {
                const QString name = QStringLiteral("%1_%2").arg(ts->name()).arg(i);
                if (!setMatch && !matches(name))
                    continue;
                ++total;
                if (results.size() >= limit)
                    continue;
                QJsonObject o;
                o.insert(L("name"), name);
                o.insert(L("tileset"), ts->name());
                o.insert(L("index"), i);
                if (Tile *tile = ts->tileAt(i)) {
                    const QString e = TileMetaInfoMgr::instance()->tileEnum(tile);
                    if (!e.isEmpty())
                        o.insert(L("enum"), e);
                }
                o.insert(L("inMap"), doc && mapTileset(doc->map(), ts->name()) != nullptr);
                results.append(o);
            }
        }
        QJsonObject r;
        r.insert(L("tiles"), results);
        r.insert(L("total"), total);
        r.insert(L("truncated"), total > results.size());
        if (total == 0) {
            QString tsPart = query;
            QString tmp; int idx = 0;
            if (splitTileName(query, tmp, idx))
                tsPart = tmp;
            r.insert(L("didYouMean"), QJsonArray::fromStringList(suggestions(tsPart, QStringList(seen.begin(), seen.end()), 8)));
        }
        return r;
    });

    s->addMethod(L("tile.query"), L("Tiles inside a rectangle, per layer, with a count of each tile name (max 4096 cells listed)."), false,
                 schemaObject(props({{"layer", T("string", "Only this layer")}, {"x", T("integer")}, {"y", T("integer")},
                                     {"w", T("integer")}, {"h", T("integer")}, {"limit", T("integer", "Cells listed, default 4096")}}),
                              req({"x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRect rect = regionParam(doc, p, "rect");
        QStringList only;
        if (p.contains(L("layer")))
            only << doc->map()->layerAt(requireLayerIndex(doc, stringParam(p, "layer"), Layer::TileLayerType))->nameWithPrefix();
        const int limit = qBound(1, intParam(p, "limit", 4096), 65536);
        const Grid g = gridFromMap(doc->map(), rect, only, QRegion(), true);
        QMap<QString, int> counts;
        QJsonArray cells;
        int total = 0;
        for (int y = 0; y < rect.height(); ++y) {
            for (int x = 0; x < rect.width(); ++x) {
                QJsonObject layers;
                for (auto it = g.layers.constBegin(); it != g.layers.constEnd(); ++it) {
                    const int i = it.value().at(y * rect.width() + x);
                    if (i <= 0)
                        continue;
                    layers.insert(it.key(), g.palette.at(i));
                    counts[g.palette.at(i)] += 1;
                }
                if (layers.isEmpty())
                    continue;
                ++total;
                if (cells.size() >= limit)
                    continue;
                QJsonObject c;
                c.insert(L("x"), rect.x() + x);
                c.insert(L("y"), rect.y() + y);
                c.insert(L("layers"), layers);
                cells.append(c);
            }
        }
        QJsonObject countObj;
        for (auto it = counts.constBegin(); it != counts.constEnd(); ++it)
            countObj.insert(it.key(), it.value());
        QJsonObject r;
        r.insert(L("rect"), rectJson(rect));
        r.insert(L("cells"), cells);
        r.insert(L("cellsWithTiles"), total);
        r.insert(L("truncated"), total > cells.size());
        r.insert(L("counts"), countObj);
        return r;
    });

    s->addMethod(L("tile.snapshot"), L("Grid of tile names per layer for a rectangle (palette form). Feed it to tile.restore, selection.paste or view.diff."), false,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"layers", stringArray("Only these layers")},
                                     {"path", T("string", "Also write the snapshot JSON here")},
                                     {"keepEmptyLayers", T("boolean", "Include layers with no tiles in the rect")}}),
                              req({"x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRect rect = regionParam(doc, p, "rect");
        const QStringList only = stringList(p.value(L("layers")));
        for (const QString &n : only)
            requireLayerIndex(doc, n, Layer::TileLayerType);
        const QJsonObject snap = gridToJson(gridFromMap(doc->map(), rect, only, QRegion(), !boolParam(p, "keepEmptyLayers", false)));
        const QString path = p.value(L("path")).toString();
        QJsonObject r;
        if (!path.isEmpty()) {
            const QString abs = QFileInfo(path).absoluteFilePath();
            QDir().mkpath(QFileInfo(abs).absolutePath());
            QFile file(abs);
            if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(snap).toJson(QJsonDocument::Compact)) < 0)
                throw Error(InternalError, QStringLiteral("Could not write %1").arg(QDir::toNativeSeparators(abs)));
            r.insert(L("path"), QDir::toNativeSeparators(abs));
        }
        r.insert(L("snapshot"), snap);
        return r;
    });

    s->addMethod(L("tile.restore"), L("Write a snapshot back into the map (empty cells are erased). One undo step."), true,
                 schemaObject(props({{"snapshot", T("object", "From tile.snapshot, or a path to its .json")},
                                     {"x", T("integer", "Default: the snapshot's x")}, {"y", T("integer", "Default: the snapshot's y")},
                                     {"layers", stringArray("Only these layers")},
                                     {"eraseEmpty", T("boolean", "Default true")},
                                     {"createLayers", T("boolean", "Create missing layers, default true")}}),
                              req({"snapshot"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const Grid g = gridFromValue(p.value(L("snapshot")));
        const PlaceResult res = placeGrid(doc, g, intParam(p, "x", g.rect.x()), intParam(p, "y", g.rect.y()), 0,
                                          boolParam(p, "eraseEmpty", true), boolParam(p, "createLayers", true),
                                          stringList(p.value(L("layers"))), ctx.dryRun, ctx.label);
        return placeResultJson(res, ctx.dryRun);
    });
}

void registerStampMethods(Server *s)
{
    s->addMethod(L("selection.copy"), L("Copy tiles of a rect (or the current tile selection) under a name, for selection.paste / stamp.place."), false,
                 schemaObject(props({{"name", T("string")}, {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"layers", stringArray("Only these layers")},
                                     {"path", T("string", "Also save it as a .json stamp file")}}), req({"name"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QRect rect;
        QRegion mask;
        if (p.contains(L("x")) || p.contains(L("rect"))) {
            rect = regionParam(doc, p, "rect");
        } else {
            mask = doc->tileSelection();
            if (mask.isEmpty())
                throw Error(InvalidParams, QStringLiteral("No rect given and the tile selection is empty"));
            rect = mask.boundingRect() & mapRect(doc);
        }
        const QStringList only = stringList(p.value(L("layers")));
        for (const QString &n : only)
            requireLayerIndex(doc, n, Layer::TileLayerType);
        const QString name = stringParam(p, "name");
        const QJsonObject snap = gridToJson(gridFromMap(doc->map(), rect, only, mask, true));
        stamps().insert(name, snap);
        QJsonObject r;
        r.insert(L("name"), name);
        r.insert(L("rect"), rectJson(rect));
        r.insert(L("layers"), QJsonArray::fromStringList(snap.value(L("layers")).toObject().keys()));
        r.insert(L("distinctTiles"), snap.value(L("tiles")).toArray().size() - 1);
        const QString path = p.value(L("path")).toString();
        if (!path.isEmpty()) {
            const QString abs = QFileInfo(path).absoluteFilePath();
            QDir().mkpath(QFileInfo(abs).absolutePath());
            QFile file(abs);
            if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(snap).toJson(QJsonDocument::Compact)) < 0)
                throw Error(InternalError, QStringLiteral("Could not write %1").arg(QDir::toNativeSeparators(abs)));
            r.insert(L("path"), QDir::toNativeSeparators(abs));
        }
        return r;
    });

    const QJsonObject pasteProps = props({{"name", T("string", "Stamp saved by selection.copy")},
                                          {"x", T("integer", "Top-left target")}, {"y", T("integer")},
                                          {"levelOffset", T("integer", "Move to another level, e.g. 1 puts 0_Floor into 1_Floor")},
                                          {"layers", stringArray("Only these source layers")},
                                          {"eraseEmpty", T("boolean", "Erase where the stamp is empty; default false (like the stamp brush)")},
                                          {"createLayers", T("boolean", "Create missing layers, default true")}});
    s->addMethod(L("selection.paste"), L("Paste a stamp from selection.copy at x,y. One undo step."), true,
                 schemaObject(pasteProps, req({"name", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString name = stringParam(p, "name");
        if (!stamps().contains(name)) {
            const QStringList hints = suggestions(name, stamps().keys());
            throw Error(NotFound, QStringLiteral("No stamp named %1%2").arg(name, didYouMean(hints)), suggestionData(hints));
        }
        const Grid g = gridFromJson(stamps().value(name));
        const PlaceResult res = placeGrid(doc, g, intParam(p, "x"), intParam(p, "y"), intParam(p, "levelOffset", 0),
                                          boolParam(p, "eraseEmpty", false), boolParam(p, "createLayers", true),
                                          stringList(p.value(L("layers"))), ctx.dryRun, ctx.label);
        return placeResultJson(res, ctx.dryRun);
    });

    QJsonObject stampProps = pasteProps;
    stampProps.insert(L("path"), T("string", "A .json stamp (selection.copy/tile.snapshot), or a .tmx/.tbx whose tile layers are stamped"));
    s->addMethod(L("stamp.place"), L("Place a stamp by name (selection.copy) or from a file (.json, .tmx, .tbx) at x,y. One undo step."), true,
                 schemaObject(stampProps, req({"x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Grid g;
        if (p.contains(L("name")) && !p.contains(L("path"))) {
            const QString name = stringParam(p, "name");
            if (!stamps().contains(name)) {
                const QStringList hints = suggestions(name, stamps().keys());
                throw Error(NotFound, QStringLiteral("No stamp named %1%2").arg(name, didYouMean(hints)), suggestionData(hints));
            }
            g = gridFromJson(stamps().value(name));
        } else {
            const QString path = pathFromMapDir(doc, stringParam(p, "path"));
            if (!QFileInfo::exists(path))
                throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(path)));
            if (path.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)) {
                g = gridFromValue(path);
            } else {
                MapInfo *info = MapManager::instance()->loadMap(path, QString(), false);
                if (!info || !info->map())
                    throw Error(InternalError, QStringLiteral("Could not load %1: %2").arg(QDir::toNativeSeparators(path), MapManager::instance()->errorString()));
                Map *src = info->map();
                g = gridFromMap(src, QRect(0, 0, src->width(), src->height()), QStringList(), QRegion(), true);
            }
        }
        const PlaceResult res = placeGrid(doc, g, intParam(p, "x"), intParam(p, "y"), intParam(p, "levelOffset", 0),
                                          boolParam(p, "eraseEmpty", false), boolParam(p, "createLayers", true),
                                          stringList(p.value(L("layers"))), ctx.dryRun, ctx.label);
        QJsonObject r = placeResultJson(res, ctx.dryRun);
        r.insert(L("size"), rectJson(QRect(0, 0, g.rect.width(), g.rect.height())));
        return r;
    });

    s->addMethod(L("stamp.list"), L("Stamps kept by selection.copy in this session; with dir, also stamp files (.json/.tmx/.tbx) in that folder."), false,
                 schemaObject(props({{"dir", T("string")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        QJsonArray list;
        for (auto it = stamps().constBegin(); it != stamps().constEnd(); ++it) {
            QJsonObject o;
            o.insert(L("name"), it.key());
            o.insert(L("w"), it.value().value(L("w")));
            o.insert(L("h"), it.value().value(L("h")));
            o.insert(L("layers"), QJsonArray::fromStringList(it.value().value(L("layers")).toObject().keys()));
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("stamps"), list);
        const QString dir = p.value(L("dir")).toString();
        if (!dir.isEmpty()) {
            QJsonArray files;
            for (const QFileInfo &fi : QDir(dir).entryInfoList(QStringList() << L("*.json") << L("*.tmx") << L("*.tbx"), QDir::Files, QDir::Name))
                files.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
            r.insert(L("files"), files);
        }
        return r;
    });
}

void registerRoomDefMethods(Server *s)
{
    s->addMethod(L("roomdef.list"), L("RoomDefs of the map (N_RoomDefs object groups)."), false,
                 schemaObject(props({{"level", T("integer", "Default: all levels")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int level = p.contains(L("level")) ? intParam(p, "level") : INT_MIN;
        QJsonArray list;
        for (ObjectGroup *og : roomDefGroups(doc->map(), level))
            for (int i = 0; i < og->objects().size(); ++i)
                list.append(roomDefJson(og, i, og->objects().at(i)));
        QJsonObject r;
        r.insert(L("roomdefs"), list);
        return r;
    });

    QJsonObject rectsSchema = arrayOf("Several rects of the same room", T("object", "{x, y, w, h}"));
    s->addMethod(L("roomdef.add"), L("Add a RoomDef (one or more rects) on a level. Several rects get the '#' suffix, as TileZed does. One undo step."), true,
                 schemaObject(props({{"name", T("string", "Room name; default roomN")}, {"level", T("integer", "Default 0")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"rects", rectsSchema}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int level = intParam(p, "level", 0);
        const QList<QRect> rects = rectsParam(p);
        if (rects.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Give x,y,w,h or rects"));
        QRect bounds;
        for (const QRect &r : rects) {
            checkRect(doc, r.x(), r.y(), r.width(), r.height());
            bounds |= r;
        }
        bool created = false;
        const QString groupName = QStringLiteral("%1_RoomDefs").arg(level);
        ObjectGroup *og = ensureObjectGroup(doc, groupName, true, true, &created);
        QString name = p.value(L("name")).toString();
        if (name.isEmpty())
            name = freeRoomName(og, rects.size() > 1);
        else if (rects.size() > 1 && !name.endsWith(QLatin1Char('#')))
            name += QLatin1Char('#');
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("add roomdef %1 (%2 rects) in %3%4").arg(name).arg(rects.size()).arg(groupName, created ? L(" (new group)") : QString()));
        og = ensureObjectGroup(doc, groupName, true, false, nullptr, QColor(Qt::blue));
        for (const QRect &r : rects)
            doc->undoStack()->push(new AddMapObject(doc, og, new MapObject(name, QStringLiteral("room"), r.topLeft(), r.size())));
        noteEdit(bounds, level);
        followEdit(doc, bounds.center().x(), bounds.center().y());
        QJsonObject r;
        r.insert(L("name"), name);
        r.insert(L("group"), groupName);
        r.insert(L("rects"), rects.size());
        return r;
    });

    s->addMethod(L("roomdef.remove"), L("Remove RoomDefs by name and/or those touching a rect (Remove RoomDefs). One undo step."), true,
                 schemaObject(props({{"level", T("integer", "Default: all levels")}, {"name", T("string")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"all", T("boolean", "Remove every RoomDef of the level(s)")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int level = p.contains(L("level")) ? intParam(p, "level") : INT_MIN;
        const QString name = p.value(L("name")).toString();
        const bool hasRect = p.contains(L("x")) || p.contains(L("rect"));
        if (name.isEmpty() && !hasRect && !boolParam(p, "all", false))
            throw Error(InvalidParams, QStringLiteral("Give name, a rect, or all:true"));
        const QRect rect = hasRect ? regionParam(doc, p, "rect") : QRect();
        QList<MapObject*> remove;
        QJsonArray names;
        for (ObjectGroup *og : roomDefGroups(doc->map(), level))
            for (MapObject *o : og->objects()) {
                if (!name.isEmpty() && o->name() != name)
                    continue;
                if (hasRect && !o->bounds().intersects(QRectF(rect)))
                    continue;
                remove << o;
                names.append(o->name());
            }
        if (!ctx.dryRun)
            for (MapObject *o : remove)
                doc->undoStack()->push(new RemoveMapObject(doc, o));
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("removed"), remove.size());
        r.insert(L("names"), names);
        return r;
    });

    s->addMethod(L("roomdef.merge"), L("Merge RoomDefs (by names or touching a rect) into one room (Merge RoomDefs). One undo step."), true,
                 schemaObject(props({{"level", T("integer", "Default 0")}, {"names", stringArray("RoomDef names to merge")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"name", T("string", "Name of the merged room; default roomN")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int level = intParam(p, "level", 0);
        const QList<ObjectGroup*> groups = roomDefGroups(doc->map(), level);
        if (groups.isEmpty())
            throw Error(NotFound, QStringLiteral("Level %1 has no RoomDefs").arg(level));
        ObjectGroup *og = groups.first();
        const QStringList names = stringList(p.value(L("names")));
        const bool hasRect = p.contains(L("x")) || p.contains(L("rect"));
        if (names.isEmpty() && !hasRect)
            throw Error(InvalidParams, QStringLiteral("Give names or a rect"));
        const QRect rect = hasRect ? regionParam(doc, p, "rect") : QRect();
        QList<MapObject*> picked;
        QRegion merged;
        for (MapObject *o : og->objects()) {
            if (!names.isEmpty() && !names.contains(o->name()))
                continue;
            if (hasRect && !o->bounds().intersects(QRectF(rect)))
                continue;
            picked << o;
            merged += o->bounds().toRect();
        }
        if (picked.isEmpty())
            throw Error(NotFound, QStringLiteral("No RoomDefs matched"));
        const QList<QRect> rects = cleanupRegion(merged);
        QString name = p.value(L("name")).toString();
        if (name.isEmpty()) {
            QStringList taken;
            for (MapObject *o : og->objects())
                if (!picked.contains(o))
                    taken << o->name();
            for (int id = 1;; ++id) {
                name = QStringLiteral("room%1%2").arg(id).arg(rects.size() > 1 ? L("#") : QString());
                const QString alt = QStringLiteral("room%1%2").arg(id).arg(rects.size() > 1 ? QString() : L("#"));
                if (!taken.contains(name) && !taken.contains(alt))
                    break;
            }
        } else if (rects.size() > 1 && !name.endsWith(QLatin1Char('#'))) {
            name += QLatin1Char('#');
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("merge %1 roomdefs into %2 (%3 rects)").arg(picked.size()).arg(name).arg(rects.size()));
        for (MapObject *o : picked)
            doc->undoStack()->push(new RemoveMapObject(doc, o));
        for (const QRect &r : rects)
            doc->undoStack()->push(new AddMapObject(doc, og, new MapObject(name, QStringLiteral("room"), r.topLeft(), r.size())));
        noteEdit(merged.boundingRect(), level);
        QJsonObject r;
        r.insert(L("name"), name);
        r.insert(L("merged"), picked.size());
        r.insert(L("rects"), rects.size());
        return r;
    });

    s->addMethod(L("roomdef.auto"), L("Create RoomDefs from the walls and floors (Auto RoomDefs), for a rect or the whole map. One undo step."), true,
                 schemaObject(props({{"level", T("integer", "Default: every level")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Map *map = doc->map();
        const QRect bounds = regionParam(doc, p, "rect");
        int lo = doc->mapComposite()->minLevel(), hi = doc->mapComposite()->maxLevel();
        if (p.contains(L("level")))
            lo = hi = intParam(p, "level");
        int rooms = 0;
        QJsonArray added;
        for (int level = lo; level <= hi; ++level) {
            RoomDefecator rd(map, level, bounds);
            rd.defecate();
            if (rd.mRegions.isEmpty())
                continue;
            const QString groupName = QStringLiteral("%1_RoomDefs").arg(level);
            ObjectGroup *og = ensureObjectGroup(doc, groupName, true, ctx.dryRun, nullptr, QColor(Qt::blue));
            QStringList taken;
            if (og)
                for (MapObject *o : og->objects()) taken << o->name();
            int i = 1;
            for (const QRegion &rgn : rd.mRegions) {
                const QList<QRect> rects = cleanupRegion(rgn);
                const QString suffix = rects.size() > 1 ? L("#") : QString();
                QString name;
                do {
                    name = QStringLiteral("room%1%2").arg(i++).arg(suffix);
                } while (taken.contains(name));
                taken << name;
                ++rooms;
                added.append(name);
                if (!ctx.dryRun)
                    for (const QRect &r : rects)
                        doc->undoStack()->push(new AddMapObject(doc, og, new MapObject(name, QStringLiteral("room"), r.topLeft(), r.size())));
            }
        }
        if (!ctx.dryRun && rooms)
            noteEdit(bounds, lo);
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("rooms"), rooms);
        r.insert(L("names"), added);
        return r;
    });
}

QJsonObject objectGroupJson(Map *map, ObjectGroup *og)
{
    QJsonObject o;
    o.insert(L("name"), og->nameWithPrefix());
    o.insert(L("level"), og->level());
    o.insert(L("index"), map->layers().indexOf(og));
    o.insert(L("color"), og->color().isValid() ? og->color().name() : QString());
    o.insert(L("visible"), og->isVisible());
    o.insert(L("objectCount"), og->objects().size());
    return o;
}

void applyShape(MapObject *o, const QJsonObject &p, bool *changed)
{
    for (const char *key : {"polygon", "polyline"}) {
        if (!p.contains(L(key)))
            continue;
        const QPolygonF pts = pointsParam(p.value(L(key)));
        if (pts.size() < 2)
            throw Error(InvalidParams, QStringLiteral("%1 needs at least 2 points").arg(L(key)));
        const QRectF b = pts.boundingRect();
        o->setPosition(b.topLeft());
        o->setSize(0, 0);
        o->setPolygon(pts.translated(-b.topLeft()));
        o->setShape(QLatin1String(key) == QLatin1String("polygon") ? MapObject::Polygon : MapObject::Polyline);
        if (changed) *changed = true;
    }
}

void registerObjectMethods(Server *s)
{
    s->addMethod(L("objectgroup.list"), L("Object groups (zones, RoomDefs, lots) of the active map."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QJsonArray list;
        for (ObjectGroup *og : doc->map()->objectGroups())
            list.append(objectGroupJson(doc->map(), og));
        QJsonObject r;
        r.insert(L("groups"), list);
        return r;
    });

    s->addMethod(L("objectgroup.add"), L("Add an object group, e.g. 0_Zones. One undo step."), true,
                 schemaObject(props({{"name", T("string", "With level prefix")}, {"color", T("string", "#RRGGBB")}}), req({"name"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString name = stringParam(p, "name");
        if (findLayer(doc->map(), name) >= 0 && doc->map()->layerAt(findLayer(doc->map(), name))->nameWithPrefix() == name)
            throw Error(InvalidParams, QStringLiteral("Layer %1 already exists").arg(name));
        QColor color;
        if (p.contains(L("color"))) {
            color = QColor(stringParam(p, "color"));
            if (!color.isValid())
                throw Error(InvalidParams, QStringLiteral("Invalid color"));
        }
        bool created = false;
        ensureObjectGroup(doc, name, true, true, &created);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("add object group %1").arg(name));
        ObjectGroup *og = ensureObjectGroup(doc, name, true, false, nullptr, color);
        return objectGroupJson(doc->map(), og);
    });

    QJsonObject pointsSchema = arrayOf("[[x, y], ...] in tiles", T("array"));
    s->addMethod(L("object.add"), L("Add a map object (zone, marker) to an object group: rect, polygon or polyline. One undo step."), true,
                 schemaObject(props({{"group", T("string", "Object group, e.g. 0_Zones; created if missing")},
                                     {"level", T("integer", "Level used when group has no prefix, default 0")},
                                     {"type", T("string", "Object type, e.g. TownZone, Forest, Nav")}, {"name", T("string")},
                                     {"x", T("number")}, {"y", T("number")}, {"w", T("number")}, {"h", T("number")},
                                     {"polygon", pointsSchema}, {"polyline", pointsSchema},
                                     {"props", T("object", "Custom properties (string values)")}}),
                              req({"group"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString group = prefixedName(stringParam(p, "group"), intParam(p, "level", 0));
        MapObject *o = new MapObject(p.value(L("name")).toString(), p.value(L("type")).toString(), QPointF(), QSizeF());
        QScopedPointer<MapObject> guard(o);
        bool shaped = false;
        applyShape(o, p, &shaped);
        if (!shaped) {
            if (!p.contains(L("x")) || !p.contains(L("y")))
                throw Error(InvalidParams, QStringLiteral("Give x, y (and w, h), polygon or polyline"));
            o->setPosition(QPointF(p.value(L("x")).toDouble(), p.value(L("y")).toDouble()));
            o->setSize(p.value(L("w")).toDouble(1), p.value(L("h")).toDouble(1));
            if (o->width() <= 0 || o->height() <= 0)
                throw Error(InvalidParams, QStringLiteral("w and h must be positive"));
        }
        const QRectF bounds = shaped ? o->polygon().boundingRect().translated(o->position()) : o->bounds();
        if (!QRectF(mapRect(doc)).adjusted(0, 0, 0.001, 0.001).contains(bounds))
            throw Error(OutOfBounds, QStringLiteral("Object is outside the map"));
        Properties props = o->properties();
        const QJsonObject pj = p.value(L("props")).toObject();
        for (auto it = pj.begin(); it != pj.end(); ++it)
            props.insert(it.key(), jsonToString(it.value()));
        o->setProperties(props);
        bool created = false;
        ensureObjectGroup(doc, group, true, true, &created);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("add object '%1' (%2) to %3%4").arg(o->name(), o->type(), group, created ? L(" (new group)") : QString()));
        ObjectGroup *og = ensureObjectGroup(doc, group, true, false, nullptr);
        doc->undoStack()->push(new AddMapObject(doc, og, guard.take()));
        noteEdit(bounds.toAlignedRect(), og->level());
        followEdit(doc, int(bounds.center().x()), int(bounds.center().y()));
        return objectJson(og, og->objects().indexOf(o), o);
    });

    s->addMethod(L("object.list"), L("Map objects, optionally filtered by group, type, name or a rect they touch."), false,
                 schemaObject(props({{"group", T("string")}, {"type", T("string")}, {"name", T("string")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QList<ObjectGroup*> groups;
        if (p.contains(L("group")))
            groups << requireObjectGroup(doc, stringParam(p, "group"));
        else
            groups = doc->map()->objectGroups();
        const bool hasRect = p.contains(L("x")) || p.contains(L("rect"));
        const QRectF rect = hasRect ? QRectF(regionParam(doc, p, "rect")) : QRectF();
        const QString type = p.value(L("type")).toString(), name = p.value(L("name")).toString();
        QJsonArray list;
        for (ObjectGroup *og : groups)
            for (int i = 0; i < og->objects().size(); ++i) {
                MapObject *o = og->objects().at(i);
                if (!type.isEmpty() && o->type() != type) continue;
                if (!name.isEmpty() && o->name() != name) continue;
                if (hasRect) {
                    const QRectF b = o->shape() == MapObject::Rectangle ? o->bounds() : o->polygon().boundingRect().translated(o->position());
                    if (!b.intersects(rect) && !rect.contains(b.topLeft())) continue;
                }
                list.append(objectJson(og, i, o));
            }
        QJsonObject r;
        r.insert(L("objects"), list);
        return r;
    });

    s->addMethod(L("object.edit"), L("Change a map object: rename, type, rect, polygon/polyline points, properties. One undo step."), true,
                 schemaObject(props({{"group", T("string")}, {"index", T("integer")}, {"name", T("string", "Find by name (when no index)")},
                                     {"rename", T("string", "New name")}, {"type", T("string")},
                                     {"x", T("number")}, {"y", T("number")}, {"w", T("number")}, {"h", T("number")},
                                     {"polygon", pointsSchema}, {"polyline", pointsSchema},
                                     {"props", T("object", "Properties to set")}, {"removeProps", stringArray("Properties to remove")}}),
                              req({"group"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        ObjectGroup *og = nullptr;
        int index = -1;
        MapObject *o = requireObject(doc, p, &og, &index);
        const QString newName = p.contains(L("rename")) ? stringParam(p, "rename") : o->name();
        const QString newType = p.contains(L("type")) ? stringParam(p, "type") : o->type();
        QPointF pos = o->position();
        QSizeF size = o->size();
        if (p.contains(L("x"))) pos.setX(p.value(L("x")).toDouble());
        if (p.contains(L("y"))) pos.setY(p.value(L("y")).toDouble());
        if (p.contains(L("w"))) size.setWidth(p.value(L("w")).toDouble());
        if (p.contains(L("h"))) size.setHeight(p.value(L("h")).toDouble());
        MapObject shapeTmp;
        shapeTmp.setPosition(pos);
        bool shaped = false;
        applyShape(&shapeTmp, p, &shaped);
        if (shaped && o->shape() == MapObject::Rectangle)
            throw Error(InvalidParams, QStringLiteral("This object is a rectangle; remove it and add a polygon instead"));
        Properties props = o->properties();
        const QJsonObject pj = p.value(L("props")).toObject();
        for (auto it = pj.begin(); it != pj.end(); ++it)
            props.insert(it.key(), jsonToString(it.value()));
        for (const QString &k : stringList(p.value(L("removeProps"))))
            props.remove(k);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("edit object %1 in %2").arg(index).arg(og->nameWithPrefix()));
        QUndoStack *us = doc->undoStack();
        if (newName != o->name() || newType != o->type())
            us->push(new ChangeMapObject(doc, o, newName, newType));
        if (shaped) {
            pos = shapeTmp.position();
            const QPolygonF oldPoly = o->polygon();
            o->setPolygon(shapeTmp.polygon());
            us->push(new ChangePolygon(doc, o, oldPoly));
        }
        if (pos != o->position()) {
            const QPointF old = o->position();
            o->setPosition(pos);
            us->push(new MoveMapObject(doc, o, old));
        }
        if (!shaped && size != o->size()) {
            const QSizeF old = o->size();
            o->setSize(size);
            us->push(new ResizeMapObject(doc, o, old));
        }
        if (props != o->properties())
            us->push(new ChangeProperties(QStringLiteral("Object"), o, props));
        noteEdit(o->bounds().toAlignedRect(), og->level());
        return objectJson(og, og->objects().indexOf(o), o);
    });

    s->addMethod(L("object.remove"), L("Remove a map object by index or name, or every object of a type with all:true. One undo step."), true,
                 schemaObject(props({{"group", T("string")}, {"index", T("integer")}, {"name", T("string")},
                                     {"type", T("string")}, {"all", T("boolean", "With type: remove every object of that type in the group")}}),
                              req({"group"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QList<MapObject*> remove;
        if (boolParam(p, "all", false)) {
            ObjectGroup *og = requireObjectGroup(doc, stringParam(p, "group"));
            const QString type = p.value(L("type")).toString();
            for (MapObject *o : og->objects())
                if (type.isEmpty() || o->type() == type)
                    remove << o;
        } else {
            remove << requireObject(doc, p, nullptr, nullptr);
        }
        if (!ctx.dryRun)
            for (MapObject *o : remove)
                doc->undoStack()->push(new RemoveMapObject(doc, o));
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("removed"), remove.size());
        return r;
    });
}

QJsonObject lotJson(MapDocument *doc, ObjectGroup *og, MapObject *o)
{
    QJsonObject j;
    j.insert(L("group"), og->nameWithPrefix());
    j.insert(L("index"), og->objects().indexOf(o));
    j.insert(L("level"), og->level());
    j.insert(L("path"), o->type());
    const QString resolved = pathFromMapDir(doc, o->type());
    j.insert(L("resolved"), QDir::toNativeSeparators(resolved));
    j.insert(L("exists"), QFileInfo::exists(resolved));
    j.insert(L("x"), int(o->x()));
    j.insert(L("y"), int(o->y()));
    j.insert(L("w"), int(o->width()));
    j.insert(L("h"), int(o->height()));
    return j;
}

QString defaultLotGroup(Map *map, int level)
{
    for (ObjectGroup *og : map->objectGroups())
        if (og->level() == level && og->name().contains(QLatin1String("Lots"), Qt::CaseInsensitive))
            return og->nameWithPrefix();
    return QStringLiteral("%1_Lots").arg(level);
}

MapObject *requireLot(MapDocument *doc, const QJsonObject &p, ObjectGroup **group)
{
    ObjectGroup *og = nullptr;
    MapObject *o = requireObject(doc, p, &og, nullptr);
    if (o->name() != QLatin1String("lot"))
        throw Error(InvalidParams, QStringLiteral("Object %1 in %2 is not a lot").arg(og->objects().indexOf(o)).arg(og->nameWithPrefix()));
    if (group) *group = og;
    return o;
}

void registerLotMethods(Server *s)
{
    s->addMethod(L("lot.list"), L("Lots (other .tmx/.tbx maps placed as 'lot' objects) in the active map."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QJsonArray list;
        for (const auto &pr : lotObjects(doc->map()))
            list.append(lotJson(doc, pr.first, pr.second));
        QJsonObject r;
        r.insert(L("lots"), list);
        return r;
    });

    s->addMethod(L("lot.add"), L("Place a .tmx or .tbx as a lot at x,y on a level. One undo step."), true,
                 schemaObject(props({{"path", T("string", "Absolute, or relative to the map's folder")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"level", T("integer", "Default 0")},
                                     {"group", T("string", "Object group; default the level's Lots group (created if missing)")}}),
                              req({"path", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString path = stringParam(p, "path");
        const QString abs = pathFromMapDir(doc, path);
        if (!QFileInfo::exists(abs))
            throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(abs)));
        if (!abs.endsWith(QLatin1String(".tmx"), Qt::CaseInsensitive) && !abs.endsWith(QLatin1String(".tbx"), Qt::CaseInsensitive))
            throw Error(InvalidParams, QStringLiteral("A lot must be a .tmx or .tbx file"));
        const int x = intParam(p, "x"), y = intParam(p, "y"), level = intParam(p, "level", 0);
        checkRect(doc, x, y, 1, 1);
        MapInfo *info = MapManager::instance()->mapInfo(abs);
        if (!info || !info->isValid())
            info = MapManager::instance()->loadMap(abs, QString(), false);
        if (!info || !info->isValid())
            throw Error(InternalError, QStringLiteral("Could not read %1: %2").arg(QDir::toNativeSeparators(abs), MapManager::instance()->errorString()));
        const QString group = p.contains(L("group")) ? prefixedName(stringParam(p, "group"), level) : defaultLotGroup(doc->map(), level);
        bool created = false;
        ensureObjectGroup(doc, group, true, true, &created);
        const QRect bounds(x, y, info->width(), info->height());
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("place lot %1 (%2x%3) at %4,%5 in %6%7").arg(path).arg(info->width()).arg(info->height())
                                .arg(x).arg(y).arg(group, created ? L(" (new group)") : QString()));
        ObjectGroup *og = ensureObjectGroup(doc, group, true, false, nullptr);
        MapObject *o = new MapObject(QStringLiteral("lot"), path, QPointF(x, y), QSizeF(info->width(), info->height()));
        doc->undoStack()->push(new AddMapObject(doc, og, o));
        noteEdit(bounds, level);
        followEdit(doc, bounds.center().x(), bounds.center().y());
        return lotJson(doc, og, o);
    });

    s->addMethod(L("lot.move"), L("Move a lot to x,y and optionally to another level. One undo step."), true,
                 schemaObject(props({{"group", T("string")}, {"index", T("integer")}, {"x", T("integer")}, {"y", T("integer")},
                                     {"level", T("integer", "Move into this level's Lots group")}}),
                              req({"group", "index", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        ObjectGroup *og = nullptr;
        MapObject *o = requireLot(doc, p, &og);
        const int x = intParam(p, "x"), y = intParam(p, "y");
        checkRect(doc, x, y, 1, 1);
        ObjectGroup *target = og;
        QString targetName = og->nameWithPrefix();
        bool created = false;
        if (p.contains(L("level")) && intParam(p, "level") != og->level()) {
            targetName = defaultLotGroup(doc->map(), intParam(p, "level"));
            target = ensureObjectGroup(doc, targetName, true, true, &created);
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("move lot %1 to %2,%3 in %4").arg(o->type()).arg(x).arg(y).arg(targetName));
        if (target != og || created) {
            target = ensureObjectGroup(doc, targetName, true, false, nullptr);
            doc->undoStack()->push(new MoveMapObjectToGroup(doc, o, target));
        }
        const QPointF old = o->position();
        if (old != QPointF(x, y)) {
            o->setPosition(QPointF(x, y));
            doc->undoStack()->push(new MoveMapObject(doc, o, old));
        }
        noteEdit(o->bounds().toAlignedRect() | QRectF(old, o->size()).toAlignedRect(), target->level());
        return lotJson(doc, target, o);
    });

    s->addMethod(L("lot.remove"), L("Remove a lot by group+index, or every lot of a path. One undo step."), true,
                 schemaObject(props({{"group", T("string")}, {"index", T("integer")}, {"path", T("string")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QList<MapObject*> remove;
        if (p.contains(L("path"))) {
            const QString want = QFileInfo(pathFromMapDir(doc, stringParam(p, "path"))).absoluteFilePath();
            for (const auto &pr : lotObjects(doc->map()))
                if (QFileInfo(pathFromMapDir(doc, pr.second->type())).absoluteFilePath().compare(want, Qt::CaseInsensitive) == 0)
                    remove << pr.second;
            if (remove.isEmpty())
                throw Error(NotFound, QStringLiteral("No lot uses %1").arg(QDir::toNativeSeparators(want)));
        } else {
            remove << requireLot(doc, p, nullptr);
        }
        if (!ctx.dryRun)
            for (MapObject *o : remove)
                doc->undoStack()->push(new RemoveMapObject(doc, o));
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("removed"), remove.size());
        return r;
    });

    s->addMethod(L("lot.fromSelection"),
                 L("Convert Selection To Lot without the dialog: writes the tiles (and RoomDefs) of a rect to a new .tmx, "
                   "optionally erases them and places the new file as a lot. One undo step."), true,
                 schemaObject(props({{"path", T("string", "New .tmx file")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"level", T("integer", "Level of the selection; default the current level")},
                                     {"levelIsometric", T("boolean", "Default true")},
                                     {"emptyLevels", T("boolean", "Keep empty upper levels, default false")},
                                     {"eraseSource", T("boolean", "Default true")},
                                     {"addLot", T("boolean", "Place the new lot where the tiles were, default true")},
                                     {"group", T("string", "Object group for the lot; default 0_Lots")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Map *map = doc->map();
        QRect bounds;
        if (p.contains(L("x")) || p.contains(L("rect")))
            bounds = regionParam(doc, p, "rect");
        else
            bounds = doc->tileSelection().boundingRect() & mapRect(doc);
        if (bounds.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Give a rect or select tiles first"));
        const QString path = QFileInfo(stringParam(p, "path")).absoluteFilePath();
        if (!path.endsWith(QLatin1String(".tmx"), Qt::CaseInsensitive))
            throw Error(InvalidParams, QStringLiteral("path must end in .tmx"));
        const int curLevel = intParam(p, "level", doc->currentLevel());
        const bool levelIso = boolParam(p, "levelIsometric", true);
        const bool emptyLevels = boolParam(p, "emptyLevels", false);
        const bool eraseSource = boolParam(p, "eraseSource", true);
        const bool addLot = boolParam(p, "addLot", true);
        const QString groupName = p.contains(L("group")) ? prefixedName(stringParam(p, "group"), 0) : defaultLotGroup(map, 0);
        if (map->orientation() == Map::LevelIsometric)
            bounds.translate(curLevel * QPoint(-3, -3));

        MapComposite *mapComposite = doc->mapComposite();
        QPoint mapOffset;
        const Map::Orientation mapOrient = levelIso ? Map::LevelIsometric : Map::Isometric;
        int mapWidth = bounds.width(), mapHeight = bounds.height();
        int maxLevel = 0;
        if (emptyLevels) {
            maxLevel = mapComposite->maxLevel();
        } else {
            for (int level = mapComposite->layerGroupCount() - 1; level >= 0; --level) {
                CompositeLayerGroup *lg = mapComposite->tileLayersForLevel(level);
                bool empty = true;
                for (TileLayer *tl : lg->layers()) {
                    QRect b2 = bounds;
                    if (map->orientation() == Map::Isometric)
                        b2.translate(-lg->level() * 3, -lg->level() * 3);
                    for (int y = b2.top(); y <= b2.bottom() && empty; y++)
                        for (int x = b2.left(); x <= b2.right(); x++)
                            if (tl->contains(x, y) && !tl->cellAt(x, y).isEmpty()) { empty = false; break; }
                    if (!empty)
                        break;
                }
                if (!empty) { maxLevel = lg->level(); break; }
            }
        }
        if (mapOrient == Map::Isometric) {
            const int offset = maxLevel * 3;
            mapOffset = QPoint(offset, offset);
            mapWidth += offset;
            mapHeight += offset;
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("write %1x%2 lot (levels 0..%3) to %4%5").arg(mapWidth).arg(mapHeight).arg(maxLevel)
                                .arg(QDir::toNativeSeparators(path), eraseSource ? L(", erase source") : QString()));
        Map *clone = new Map(mapOrient, mapWidth, mapHeight, map->tileWidth(), map->tileHeight());
        for (Tileset *ts : map->tilesets())
            clone->addTileset(ts);
        QUndoStack *undoStack = doc->undoStack();
        const QRegion oldSelection = doc->tileSelection();
        int roomDefs = 0;
        for (Layer *layer : map->layers()) {
            if (TileLayer *tl = layer->asTileLayer()) {
                const int level = tl->level();
                if (level > maxLevel)
                    continue;
                TileLayer *cloneLayer = new TileLayer(tl->name(), 0, 0, mapWidth, mapHeight);
                cloneLayer->setLevel(level);
                clone->addLayer(cloneLayer);
                int offset = 0, offsetSrc = 0;
                if (mapOrient == Map::Isometric)
                    offset = mapOffset.x() - level * 3;
                if (map->orientation() == Map::Isometric)
                    offsetSrc = -level * 3;
                for (int y = bounds.top(); y <= bounds.bottom(); y++)
                    for (int x = bounds.left(); x <= bounds.right(); x++) {
                        if (x + offsetSrc < 0 || y + offsetSrc < 0 || !tl->contains(x + offsetSrc, y + offsetSrc))
                            continue;
                        cloneLayer->setCell(offset + x - bounds.left(), offset + y - bounds.top(), tl->cellAt(x + offsetSrc, y + offsetSrc));
                    }
                if (eraseSource) {
                    QRect eraseRect = bounds.translated(offsetSrc, offsetSrc) & tl->bounds();
                    const QRegion eraseRegion(eraseRect);
                    if (!eraseRect.isEmpty()) {
                        if (eraseRegion != doc->tileSelection())
                            undoStack->push(new ChangeTileSelection(doc, eraseRegion));
                        undoStack->push(new EraseTiles(doc, tl, eraseRegion));
                    }
                }
            }
            if (ObjectGroup *og = layer->asObjectGroup()) {
                if (og->name().endsWith(QLatin1String("RoomDefs"))) {
                    ObjectGroup *cloneLayer = new ObjectGroup(og->name(), 0, 0, mapWidth, mapHeight);
                    cloneLayer->setColor(og->color());
                    cloneLayer->setLevel(og->level());
                    clone->addLayer(cloneLayer);
                    QPoint offset = mapOffset;
                    if (map->orientation() == Map::LevelIsometric && mapOrient == Map::Isometric)
                        offset -= QPoint(3, 3) * og->level();
                    if (map->orientation() == Map::Isometric && mapOrient == Map::LevelIsometric)
                        offset = QPoint(3, 3) * og->level();
                    QList<MapObject*> remove;
                    for (MapObject *object : og->objects()) {
                        QRectF objectBounds = object->bounds();
                        if (map->orientation() == Map::Isometric)
                            objectBounds.translate(og->level() * QPointF(3, 3));
                        if (objectBounds.intersects(bounds)) {
                            cloneLayer->addObject(new MapObject(object->name(), object->type(),
                                                                offset + object->position() - bounds.topLeft(), object->size()));
                            remove += object;
                            ++roomDefs;
                        }
                    }
                    if (eraseSource)
                        for (MapObject *object : remove)
                            undoStack->push(new RemoveMapObject(doc, object));
                }
            }
        }
        QDir().mkpath(QFileInfo(path).absolutePath());
        TmxMapWriter writer;
        const bool written = writer.write(clone, path);
        const QString writeError = writer.errorString();
        const QSize cloneSize = clone->size();
        delete clone;
        if (!written)
            throw Error(InternalError, QStringLiteral("Could not write %1: %2").arg(QDir::toNativeSeparators(path), writeError));
        QJsonObject r;
        if (addLot) {
            ObjectGroup *og = ensureObjectGroup(doc, groupName, true, false, nullptr);
            MapObject *o = new MapObject(QStringLiteral("lot"), path, bounds.topLeft() - mapOffset, cloneSize);
            undoStack->push(new AddMapObject(doc, og, o));
            r.insert(L("lot"), lotJson(doc, og, o));
        }
        if (oldSelection != doc->tileSelection())
            undoStack->push(new ChangeTileSelection(doc, oldSelection));
        noteEdit(bounds, curLevel);
        r.insert(L("path"), QDir::toNativeSeparators(path));
        r.insert(L("width"), cloneSize.width());
        r.insert(L("height"), cloneSize.height());
        r.insert(L("maxLevel"), maxLevel);
        r.insert(L("roomDefs"), roomDefs);
        return r;
    });
}

Lua::LuaToolInfo requireTool(const QString &name)
{
    QStringList errors;
    const QList<Lua::LuaToolInfo> tools = luaTools(&errors);
    QStringList labels;
    for (const Lua::LuaToolInfo &t : tools) {
        labels << t.mLabel;
        if (t.mLabel.compare(name, Qt::CaseInsensitive) == 0
                || QFileInfo(t.mScript).completeBaseName().compare(name, Qt::CaseInsensitive) == 0
                || QFileInfo(t.mScript).fileName().compare(name, Qt::CaseInsensitive) == 0)
            return t;
    }
    const QStringList hints = suggestions(name, labels);
    throw Error(NotFound, QStringLiteral("No Lua tool %1 in LuaTools.txt%2").arg(name, didYouMean(hints)), suggestionData(hints));
}

int toolLayerIndex(MapDocument *doc, const QJsonObject &p)
{
    if (p.contains(L("layer")))
        return requireLayerIndex(doc, stringParam(p, "layer"), Layer::TileLayerType);
    return doc->currentLayerIndex();
}

void registerLuaMethods(Server *s)
{
    s->addMethod(L("lua.tools"), L("Lua tools from LuaTools.txt with their options (needs an open map to read options)."), false, QJsonObject(),
                 [](const QJsonObject &, Context &ctx) -> QJsonValue {
        QStringList errors;
        const QList<Lua::LuaToolInfo> tools = luaTools(&errors);
        MapDocument *doc = docs()->currentDocument();
        QJsonArray list;
        for (const Lua::LuaToolInfo &t : tools) {
            QJsonObject o;
            o.insert(L("label"), t.mLabel);
            o.insert(L("script"), QDir::toNativeSeparators(t.mScript));
            o.insert(L("name"), QFileInfo(t.mScript).completeBaseName());
            o.insert(L("dialogTitle"), t.mDialogTitle);
            o.insert(L("exists"), QFileInfo::exists(t.mScript));
            if (doc && QFileInfo::exists(t.mScript)) {
                try {
                    const QString code = toolHarness(t.mScript, doc, qMax(0, doc->currentLayerIndex())) +
                            QStringLiteral(
                                "for _, o in ipairs(__opts) do\n"
                                "  local items = {}\n"
                                "  for _, it in ipairs(o.items or o.choices or {}) do items[#items + 1] = tostring(it) end\n"
                                "  print('\\1OPT', tostring(o.name), tostring(o.label), tostring(o.type), tostring(o.default),"
                                " tostring(o.min), tostring(o.max), table.concat(items, '\\2'))\n"
                                "end\n");
                    const LuaRun run = runLua(doc, code, false, ctx.label);
                    QJsonArray opts;
                    for (const QString &line : run.output) {
                        if (!line.startsWith(QStringLiteral("\x01OPT")))
                            continue;
                        const QStringList f = line.split(QLatin1Char('\t'));
                        if (f.size() < 8)
                            continue;
                        QJsonObject opt;
                        opt.insert(L("name"), f[1]);
                        opt.insert(L("label"), f[2]);
                        opt.insert(L("type"), f[3]);
                        if (f[4] != QLatin1String("nil")) opt.insert(L("default"), f[4]);
                        if (f[5] != QLatin1String("nil")) opt.insert(L("min"), f[5].toInt());
                        if (f[6] != QLatin1String("nil")) opt.insert(L("max"), f[6].toInt());
                        if (!f[7].isEmpty()) opt.insert(L("items"), QJsonArray::fromStringList(f[7].split(QChar(2))));
                        opts.append(opt);
                    }
                    o.insert(L("options"), opts);
                } catch (const Error &e) {
                    o.insert(L("optionsError"), e.message);
                }
            }
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("tools"), list);
        r.insert(L("files"), QJsonArray::fromStringList(luaToolFiles()));
        if (!errors.isEmpty())
            r.insert(L("errors"), QJsonArray::fromStringList(errors));
        return r;
    });

    QJsonObject modifiersSchema = T("object", "{alt, control, shift} as in the tool (e.g. curb: alt = far side, control = raise/lower)");
    s->addMethod(L("lua.runTool"),
                 L("Run a LuaTools.txt tool without the mouse: press at x,y, drag to x2,y2, release. Coordinates may be fractional "
                   "(the fraction picks the tile corner, as with the mouse). Options as in the tool dialog. One undo step."), true,
                 schemaObject(props({{"name", T("string", "Tool label (e.g. Draw Curb) or script name (tool-curb)")},
                                     {"x", T("number")}, {"y", T("number")}, {"x2", T("number", "Default x")}, {"y2", T("number", "Default y")},
                                     {"options", T("object", "name -> value; list options take the item label or its 1-based index")},
                                     {"modifiers", modifiersSchema},
                                     {"layer", T("string", "Layer the tool sees as current; default the current layer")}}),
                              req({"name", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const Lua::LuaToolInfo tool = requireTool(stringParam(p, "name"));
        if (!QFileInfo::exists(tool.mScript))
            throw Error(NotFound, QStringLiteral("Tool script not found: %1").arg(QDir::toNativeSeparators(tool.mScript)));
        const int layerIndex = toolLayerIndex(doc, p);
        if (layerIndex < 0)
            throw Error(InvalidParams, QStringLiteral("No current layer; pass layer"));
        const double x = p.value(L("x")).toDouble(), y = p.value(L("y")).toDouble();
        const double x2 = p.value(L("x2")).toDouble(x), y2 = p.value(L("y2")).toDouble(y);
        if (!QRectF(mapRect(doc)).contains(QPointF(x, y)) || !QRectF(mapRect(doc)).contains(QPointF(x2, y2)))
            throw Error(OutOfBounds, QStringLiteral("Tool points are outside the map"));
        const QJsonObject mods = p.value(L("modifiers")).toObject();
        QString code = toolHarness(tool.mScript, doc, layerIndex);
        code += QStringLiteral("local __given = %1\n").arg(luaValue(p.value(L("options")).toObject()));
        code += QStringLiteral(
            "for _, o in ipairs(__opts) do\n"
            "  local v = __given[o.name]\n"
            "  if v == nil then\n"
            "    if o.type == 'list' then v = (type(o.default) == 'number' and o.default) or 1 else v = o.default end\n"
            "  elseif o.type == 'list' and type(v) == 'string' then\n"
            "    local found = nil\n"
            "    for i, it in ipairs(o.items or {}) do if it == v then found = i end end\n"
            "    if found == nil then error('option ' .. o.name .. ': no item ' .. v) end\n"
            "    v = found\n"
            "  elseif o.type == 'list' or o.type == 'int' then v = math.floor(v) end\n"
            "  __given[o.name] = nil\n"
            "  if setOption then setOption(o.name, v) end\n"
            "end\n"
            "for k, _ in pairs(__given) do error('unknown option ' .. tostring(k)) end\n"
            "local B = {left = true}\n"
            "local M = {alt = %5, control = %6, shift = %7}\n"
            "__pzb_dragged = (%1 ~= %3) or (%2 ~= %4)\n"
            "if activate then activate() end\n"
            "if mousePressed then mousePressed(B, %1, %2, M) end\n"
            "if mouseMoved then mouseMoved(B, %3, %4, M) end\n"
            "if mouseReleased then mouseReleased(B, %3, %4, M) end\n"
            "if deactivate then deactivate() end\n"
            "result(__pzb_applied)\n")
            .arg(x, 0, 'g', 12).arg(y, 0, 'g', 12).arg(x2, 0, 'g', 12).arg(y2, 0, 'g', 12)
            .arg(mods.value(L("alt")).toBool() ? L("true") : L("nil"))
            .arg(mods.value(L("control")).toBool() ? L("true") : L("nil"))
            .arg(mods.value(L("shift")).toBool() ? L("true") : L("nil"));
        const LuaRun run = runLua(doc, code, !ctx.dryRun, ctx.label);
        if (!ctx.dryRun)
            followEdit(doc, int((x + x2) / 2), int((y + y2) / 2));
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("tool"), tool.mLabel);
        r.insert(L("applyCalls"), run.result.toInt());
        r.insert(L("output"), QJsonArray::fromStringList(run.output));
        return r;
    });

    s->addMethod(L("lua.scripts"), L("Lua scripts in the TileZed lua folders (name, path, first comment lines)."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        QSet<QString> seen;
        for (const QString &dir : {luaDir(), Preferences::instance()->configPath(QLatin1String("lua"))}) {
            for (const QFileInfo &fi : QDir(dir).entryInfoList(QStringList() << L("*.lua"), QDir::Files, QDir::Name)) {
                const QString id = fi.canonicalFilePath().toLower();
                if (seen.contains(id))
                    continue;
                seen.insert(id);
                QJsonObject o;
                const QString name = fi.completeBaseName();
                o.insert(L("name"), name);
                o.insert(L("path"), QDir::toNativeSeparators(fi.absoluteFilePath()));
                o.insert(L("kind"), name.startsWith(QLatin1String("tool-")) ? (name.endsWith(QLatin1String("-data")) ? L("tool-data") : L("tool")) : L("script"));
                const QString d = scriptDescription(fi.absoluteFilePath());
                if (!d.isEmpty())
                    o.insert(L("description"), d);
                list.append(o);
            }
        }
        QJsonObject r;
        r.insert(L("scripts"), list);
        r.insert(L("dir"), QDir::toNativeSeparators(luaDir()));
        return r;
    });

    s->addMethod(L("lua.runScript"),
                 L("Run a script from the TileZed lua folder on the active map, without the file dialog. Global 'args' holds the "
                   "arguments; with a rect the script sees it as the tile selection. One undo step."), true,
                 schemaObject(props({{"name", T("string", "Script name (fix-sand) or path")}, {"args", T("object")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}}),
                              req({"name"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString name = stringParam(p, "name");
        const QString path = findLuaScript(name);
        if (path.isEmpty()) {
            QStringList names;
            for (const QFileInfo &fi : QDir(luaDir()).entryInfoList(QStringList() << L("*.lua"), QDir::Files))
                names << fi.completeBaseName();
            const QStringList hints = suggestions(name, names);
            throw Error(NotFound, QStringLiteral("No Lua script %1%2").arg(name, didYouMean(hints)), suggestionData(hints));
        }
        QString code = QStringLiteral("args = %1\nscriptDirectory = %2\n")
                .arg(luaValue(p.value(L("args")).toObject()), luaPathLiteral(QFileInfo(path).absolutePath()));
        const bool hasRect = p.contains(L("x")) || p.contains(L("rect"));
        if (hasRect) {
            const QRect r = regionParam(doc, p, "rect");
            code += QStringLiteral("local __sel = map:tileSelection()\nlocal __r = Region:new()\n__r:unite(%1, %2, %3, %4)\nmap:setTileSelection(__r)\n")
                    .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
        }
        code += QStringLiteral("dofile(%1)\n").arg(luaPathLiteral(path));
        if (hasRect)
            code += QStringLiteral("map:setTileSelection(__sel)\n");
        const LuaRun run = runLua(doc, code, !ctx.dryRun, ctx.label);
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        r.insert(L("script"), QDir::toNativeSeparators(path));
        r.insert(L("output"), QJsonArray::fromStringList(run.output));
        if (!run.result.isUndefined())
            r.insert(L("result"), run.result);
        return r;
    });
}

struct PropTarget
{
    QString kind;
    Object *object = nullptr;
    QString label;
    QString tiledefPath;
    QString tilesetName;
    int tileIndex = -1;
};

PropTarget resolvePropTarget(MapDocument *doc, const QJsonObject &p)
{
    PropTarget t;
    t.kind = stringParam(p, "target").toLower();
    if (t.kind == L("map")) {
        t.object = doc->map();
        t.label = QStringLiteral("Map");
    } else if (t.kind == L("layer")) {
        t.object = doc->map()->layerAt(requireLayerIndex(doc, stringParam(p, "layer")));
        t.label = QStringLiteral("Layer");
    } else if (t.kind == L("tile") || t.kind == L("tiledef")) {
        const QString tile = stringParam(p, "tile");
        if (!splitTileName(tile, t.tilesetName, t.tileIndex))
            throw Error(InvalidParams, QStringLiteral("'%1' is not a tile name").arg(tile));
        if (t.kind == L("tile")) {
            Tileset *ts = mapTileset(doc->map(), t.tilesetName);
            if (!ts)
                throw Error(NotFound, QStringLiteral("Tileset %1 is not in this map (tileset.add it first)").arg(t.tilesetName));
            Tile *tl = ts->tileAt(t.tileIndex);
            if (!tl)
                throw Error(NotFound, QStringLiteral("Tileset %1 has no tile %2").arg(t.tilesetName).arg(t.tileIndex));
            t.object = tl;
            t.label = QStringLiteral("Tile");
        } else {
            t.tiledefPath = QFileInfo(stringParam(p, "path")).absoluteFilePath();
            if (!QFileInfo::exists(t.tiledefPath))
                throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(t.tiledefPath)));
        }
    } else {
        throw Error(InvalidParams, QStringLiteral("target must be map, layer, tile or tiledef"));
    }
    return t;
}

TileDefTile *tiledefTile(TileDefFile &file, const PropTarget &t)
{
    if (!file.read(t.tiledefPath))
        throw Error(InternalError, QStringLiteral("Could not read %1: %2").arg(QDir::toNativeSeparators(t.tiledefPath), file.errorString()));
    TileDefTileset *ts = file.tileset(t.tilesetName);
    if (!ts) {
        const QStringList hints = suggestions(t.tilesetName, file.tilesetNames());
        throw Error(NotFound, QStringLiteral("%1 has no tileset %2%3").arg(QFileInfo(t.tiledefPath).fileName(), t.tilesetName, didYouMean(hints)), suggestionData(hints));
    }
    TileDefTile *tile = ts->tileAt(t.tileIndex);
    if (!tile)
        throw Error(NotFound, QStringLiteral("Tileset %1 has no tile %2 in %3").arg(t.tilesetName).arg(t.tileIndex).arg(QFileInfo(t.tiledefPath).fileName()));
    return tile;
}

void registerPropsMethods(Server *s)
{
    const QJsonObject targetProps = props({{"target", T("string", "map, layer, tile (tileset tile in the .tmx) or tiledef (.tiles file)")},
                                           {"layer", T("string", "For target layer")},
                                           {"tile", T("string", "For tile/tiledef, e.g. fixtures_doors_01_0")},
                                           {"path", T("string", "For tiledef: the .tiles file")}});
    s->addMethod(L("props.get"), L("Custom properties of the map, a layer, a tile (.tmx) or a tile in a .tiles file."), false,
                 schemaObject(targetProps, req({"target"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = docs()->currentDocument();
        if (!doc && stringParam(p, "target").toLower() != L("tiledef"))
            doc = requireDoc();
        const PropTarget t = resolvePropTarget(doc, p);
        QJsonObject r;
        r.insert(L("target"), t.kind);
        if (t.kind == L("tiledef")) {
            TileDefFile file;
            QMap<QString, QString> props = tiledefTile(file, t)->currentProperties();
            QJsonObject o;
            for (auto it = props.constBegin(); it != props.constEnd(); ++it)
                o.insert(it.key(), it.value());
            r.insert(L("props"), o);
        } else {
            r.insert(L("props"), propertiesJson(t.object->properties()));
        }
        return r;
    });

    QJsonObject setProps = targetProps;
    setProps.insert(L("set"), T("object", "name -> value"));
    setProps.insert(L("remove"), stringArray("Names to remove"));
    s->addMethod(L("props.set"), L("Set or remove custom properties (map/layer/tile: one undo step; tiledef: writes the .tiles file)."), true,
                 schemaObject(setProps, req({"target"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = docs()->currentDocument();
        if (!doc && stringParam(p, "target").toLower() != L("tiledef"))
            doc = requireDoc();
        const PropTarget t = resolvePropTarget(doc, p);
        const QJsonObject set = p.value(L("set")).toObject();
        const QStringList remove = stringList(p.value(L("remove")));
        if (set.isEmpty() && remove.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Nothing to change: give set or remove"));
        QJsonObject r;
        r.insert(L("target"), t.kind);
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        if (t.kind == L("tiledef")) {
            TileDefFile file;
            TileDefTile *tile = tiledefTile(file, t);
            QMap<QString, QString> props = tile->currentProperties();
            for (auto it = set.begin(); it != set.end(); ++it)
                props.insert(it.key(), jsonToString(it.value()));
            for (const QString &k : remove)
                props.remove(k);
            if (!ctx.dryRun) {
                tile->mProperties = props;
                tile->mPropertyUI.FromProperties(props);
                if (!file.write(t.tiledefPath))
                    throw Error(InternalError, QStringLiteral("Could not write %1: %2").arg(QDir::toNativeSeparators(t.tiledefPath), file.errorString()));
            }
            QJsonObject o;
            for (auto it = props.constBegin(); it != props.constEnd(); ++it)
                o.insert(it.key(), it.value());
            r.insert(L("props"), o);
            return r;
        }
        Properties props = t.object->properties();
        for (auto it = set.begin(); it != set.end(); ++it)
            props.insert(it.key(), jsonToString(it.value()));
        for (const QString &k : remove)
            props.remove(k);
        if (!ctx.dryRun && props != t.object->properties())
            doc->undoStack()->push(new ChangeProperties(t.label, t.object, props));
        r.insert(L("props"), propertiesJson(props));
        return r;
    });
}

void collectRuleFiles(const QString &path, QStringList &tmx, QStringList &errors, QSet<QString> &visited)
{
    const QString abs = QFileInfo(path).absoluteFilePath();
    if (visited.contains(abs))
        return;
    visited.insert(abs);
    if (abs.endsWith(QLatin1String(".tmx"), Qt::CaseInsensitive)) {
        tmx << abs;
        return;
    }
    QFile file(abs);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        errors << QStringLiteral("Could not read %1").arg(QDir::toNativeSeparators(abs));
        return;
    }
    const QDir dir = QFileInfo(abs).absoluteDir();
    for (const QString &raw : QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1String("//")))
            continue;
        const QString f = QFileInfo(line).isRelative() ? dir.filePath(line) : line;
        if (!QFileInfo::exists(f))
            errors << QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(f));
        else if (f.endsWith(QLatin1String(".tmx"), Qt::CaseInsensitive) || f.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive))
            collectRuleFiles(f, tmx, errors, visited);
    }
}

void registerMapMethods(Server *s)
{
    s->addMethod(L("automap.run"),
                 L("Apply Automapping rules without dialogs: the map's automapping-rules.txt, or a rules .txt/.tmx you pass "
                   "(optionally only inside a rect). One undo step."), true,
                 schemaObject(props({{"rules", T("string", "Rules list .txt or a rule map .tmx; default the map's own rules")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRect rect = regionParam(doc, p, "rect");
        QJsonObject r;
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        if (!p.contains(L("rules"))) {
            AutomappingManager *mgr = AutomappingManager::instance();
            const QString rulesPath = mgr->rulesFilePath();
            r.insert(L("rules"), QDir::toNativeSeparators(rulesPath));
            if (rulesPath.isEmpty())
                throw Error(InvalidParams, QStringLiteral("Save the map first, or pass rules"));
            if (!QFileInfo::exists(rulesPath))
                throw Error(NotFound, QStringLiteral("No automapping rules at %1; pass rules").arg(QDir::toNativeSeparators(rulesPath)));
            if (rect != mapRect(doc))
                throw Error(InvalidParams, QStringLiteral("A rect needs an explicit rules path"));
            if (ctx.dryRun)
                return r;
            QString dialog;
            runWithoutDialogs([&]() { mgr->autoMap(); }, &dialog);
            if (!mgr->warningString().isEmpty())
                r.insert(L("warnings"), mgr->warningString().trimmed());
            if (!mgr->errorString().isEmpty())
                throw Error(ScriptError, mgr->errorString().trimmed());
            noteEdit(rect, doc->currentLevel());
            return r;
        }
        QStringList tmx, errors;
        QSet<QString> visited;
        collectRuleFiles(pathFromMapDir(doc, stringParam(p, "rules")), tmx, errors, visited);
        if (!errors.isEmpty())
            throw Error(NotFound, errors.join(QLatin1Char('\n')));
        if (tmx.isEmpty())
            throw Error(InvalidParams, QStringLiteral("No rule maps found"));
        QJsonArray ruleArr;
        for (const QString &f : tmx)
            ruleArr.append(QDir::toNativeSeparators(f));
        r.insert(L("ruleMaps"), ruleArr);
        QVector<AutoMapper*> mappers;
        QStringList warnings;
        for (const QString &f : tmx) {
            TmxMapReader reader;
            Map *rules = reader.read(f);
            if (!rules) {
                errors << QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(f), reader.errorString());
                continue;
            }
            TilesetManager::instance()->addReferences(rules->tilesets());
            AutoMapper *a = new AutoMapper(doc, rules, f);
            if (!a->warningString().isEmpty())
                warnings << a->warningString().trimmed();
            if (!a->errorString().isEmpty()) {
                errors << a->errorString().trimmed();
                delete a;
                continue;
            }
            mappers << a;
        }
        if (!errors.isEmpty()) {
            qDeleteAll(mappers);
            throw Error(ScriptError, errors.join(QLatin1Char('\n')));
        }
        if (!ctx.dryRun) {
            QRegion where(rect);
            doc->undoStack()->push(new AutoMapperWrapper(doc, mappers, &where));
            for (AutoMapper *a : mappers) {
                if (!a->warningString().isEmpty())
                    warnings << a->warningString().trimmed();
                if (!a->errorString().isEmpty())
                    errors << a->errorString().trimmed();
            }
            noteEdit(rect, doc->currentLevel());
        }
        qDeleteAll(mappers);
        if (!warnings.isEmpty())
            r.insert(L("warnings"), QJsonArray::fromStringList(warnings));
        if (!errors.isEmpty())
            throw Error(ScriptError, errors.join(QLatin1Char('\n')));
        return r;
    });

    s->addMethod(L("map.resize"), L("Resize the map (Resize Map without the dialog); offset moves the old content. One undo step."), true,
                 schemaObject(props({{"width", T("integer")}, {"height", T("integer")},
                                     {"offsetX", T("integer", "Default 0")}, {"offsetY", T("integer", "Default 0")}}),
                              req({"width", "height"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QSize size(intParam(p, "width"), intParam(p, "height"));
        const QPoint offset(intParam(p, "offsetX", 0), intParam(p, "offsetY", 0));
        if (size.width() < 1 || size.width() > MAX_MAP_DIMENSION || size.height() < 1 || size.height() > MAX_MAP_DIMENSION)
            throw Error(InvalidParams, QStringLiteral("Map dimensions must be between 1 and %1 tiles").arg(MAX_MAP_DIMENSION));
        const QRect keep = QRect(QPoint(), size).translated(-offset);
        int lost = 0;
        for (TileLayer *tl : doc->map()->tileLayers())
            for (int y = 0; y < tl->height(); ++y)
                for (int x = 0; x < tl->width(); ++x)
                    if (!tl->cellAt(x, y).isEmpty() && !keep.contains(x + tl->x(), y + tl->y()))
                        ++lost;
        QJsonObject r;
        r.insert(L("width"), size.width());
        r.insert(L("height"), size.height());
        r.insert(L("croppedTiles"), lost);
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }
        if (size == doc->map()->size() && offset.isNull())
            return r;
        doc->resizeMap(size, offset);
        noteEdit(QRect(QPoint(), size), -1);
        return r;
    });

    s->addMethod(L("map.offset"), L("Shift layer contents (Offset Map without the dialog), optionally wrapping. One undo step."), true,
                 schemaObject(props({{"dx", T("integer")}, {"dy", T("integer")}, {"layers", stringArray("Default: every layer")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"wrapX", T("boolean")}, {"wrapY", T("boolean")}}),
                              req({"dx", "dy"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QPoint offset(intParam(p, "dx"), intParam(p, "dy"));
        const QRect bounds = regionParam(doc, p, "rect");
        QList<int> indexes;
        const QStringList names = stringList(p.value(L("layers")));
        if (names.isEmpty())
            for (int i = 0; i < doc->map()->layerCount(); ++i) indexes << i;
        else
            for (const QString &n : names) indexes << requireLayerIndex(doc, n);
        if (offset.isNull())
            throw Error(InvalidParams, QStringLiteral("dx and dy are both 0"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("offset %1 layer(s) by %2,%3").arg(indexes.size()).arg(offset.x()).arg(offset.y()));
        doc->offsetMap(indexes, offset, bounds, boolParam(p, "wrapX", false), boolParam(p, "wrapY", false));
        noteEdit(bounds, -1);
        QJsonObject r = okObject();
        r.insert(L("layers"), indexes.size());
        return r;
    });

    s->addMethod(L("map.saveImage"), L("Render the whole map (or a rect / one level) to a PNG, like Save As Image, without the dialog."), false,
                 schemaObject(props({{"path", T("string", "PNG to write")}, {"level", T("integer", "Only this level")},
                                     {"scale", T("number", "Default 0.25")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"lots", T("boolean", "Draw lots, default true")}, {"objects", T("boolean", "Draw object layers, default false")},
                                     {"noRender", T("boolean", "Draw NoRender layers, default false")},
                                     {"visibleOnly", T("boolean", "Only visible layers, default false")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const double scale = p.value(L("scale")).toDouble(0.25);
        if (scale <= 0 || scale > 4)
            throw Error(InvalidParams, QStringLiteral("scale must be > 0 and <= 4"));
        QRect rect;
        if (p.contains(L("x")) || p.contains(L("rect")))
            rect = regionParam(doc, p, "rect");
        const QImage image = renderMapImage(doc, p.contains(L("level")) ? intParam(p, "level") : INT_MIN, scale,
                                            boolParam(p, "lots", true), boolParam(p, "objects", false),
                                            boolParam(p, "noRender", false), boolParam(p, "visibleOnly", false), rect);
        return imageResult(image, stringParam(p, "path"));
    });
}

void registerCheckMethods(Server *s)
{
    QJsonObject rulesSchema = stringArray("missing-tile, orphan-blend, duplicate-blend, curb, wall-corner, opening-outside-wall, traffic-line, wrong-layer, cell-border");
    s->addMethod(L("map.lint"),
                 L("Find placement errors: missing tiles, blends without their terrain, duplicate blends, loose curbs, open wall corners, "
                   "doors/windows off walls, traffic lines off asphalt or across intersections, tiles in the wrong layer, cell border "
                   "mismatches. fix:true repairs the simple ones in one undo step."), true,
                 schemaObject(props({{"region", T("object", "{x, y, w, h}; default the whole map")},
                                     {"rules", rulesSchema}, {"fix", T("boolean", "Default false")},
                                     {"limit", T("integer", "Max issues listed, default 1000")},
                                     {"options", T("object", "asphalt: [tileset prefixes], lines: [prefixes], roadWidth (default 12), borderLayers")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        LintContext c;
        c.doc = doc;
        c.region = regionParam(doc, p, "region");
        c.limit = qBound(1, intParam(p, "limit", 1000), 100000);
        c.options = p.value(L("options")).toObject();
        QStringList known;
        for (const char *r : LintRules) known << L(r);
        for (const QString &r : stringList(p.value(L("rules")))) {
            if (!known.contains(r)) {
                const QStringList hints = suggestions(r, known);
                throw Error(InvalidParams, QStringLiteral("Unknown lint rule %1%2").arg(r, didYouMean(hints)), suggestionData(hints));
            }
            c.rules.insert(r);
        }
        const QList<LevelCells> levels = levelCells(doc->map());
        if (c.wants("missing-tile")) lintMissingTiles(c, levels);
        if (c.wants("orphan-blend") || c.wants("duplicate-blend")) lintBlends(c, levels);
        if (c.wants("curb")) lintCurbs(c, levels);
        if (c.wants("wall-corner") || c.wants("opening-outside-wall")) lintWalls(c, levels);
        if (c.wants("traffic-line")) lintTraffic(c, levels);
        if (c.wants("wrong-layer")) lintLayers(c, levels);
        if (c.wants("cell-border")) lintCellBorder(c);
        QJsonArray issues;
        int fixable = 0;
        for (const LintIssue &i : c.issues) {
            QJsonObject o;
            o.insert(L("rule"), i.rule);
            o.insert(L("x"), i.x);
            o.insert(L("y"), i.y);
            o.insert(L("layer"), i.layer);
            o.insert(L("message"), i.message);
            o.insert(L("suggestion"), i.suggestion);
            o.insert(L("fixable"), i.fixable);
            fixable += i.fixable;
            issues.append(o);
        }
        QJsonObject counts;
        int total = 0;
        for (auto it = c.counts.constBegin(); it != c.counts.constEnd(); ++it) {
            counts.insert(it.key(), it.value());
            total += it.value();
        }
        QJsonObject r;
        r.insert(L("issues"), issues);
        r.insert(L("counts"), counts);
        r.insert(L("total"), total);
        r.insert(L("truncated"), c.truncated);
        r.insert(L("fixable"), fixable);
        if (boolParam(p, "fix", false)) {
            QSet<QString> seen;
            QString code = QStringLiteral("local L = {}\nlocal function lay(n) local l = L[n]; if l == nil then l = tileLayerNamed(n); L[n] = l end; return l end\n");
            int ops = 0;
            QRect bounds;
            for (const FixOp &f : c.fixes) {
                const QString key = QStringLiteral("%1|%2|%3|%4").arg(f.layer).arg(f.x).arg(f.y).arg(f.tile);
                if (seen.contains(key))
                    continue;
                seen.insert(key);
                if (f.tile.isEmpty())
                    code += QStringLiteral("lay(%1):clearTile(%2, %3)\n").arg(luaQuote(f.layer)).arg(f.x).arg(f.y);
                else
                    code += QStringLiteral("setTileChecked(lay(%1), %2, %3, %4)\n").arg(luaQuote(f.layer)).arg(f.x).arg(f.y).arg(luaQuote(f.tile));
                ++ops;
                bounds |= QRect(f.x, f.y, 1, 1);
            }
            if (ops && !ctx.dryRun)
                runLua(doc, code, true, ctx.label);
            r.insert(L("fixed"), ctx.dryRun ? 0 : ops);
            if (ctx.dryRun)
                r.insert(L("wouldFix"), ops);
        }
        return r;
    });

    s->addMethod(L("check.map"), L("Check Maps without the window: missing tile sources, invisible tiles, vegetation rules, rearranged tiles. "
                                   "Checks the active map, or a .tmx you pass."), false,
                 schemaObject(props({{"path", T("string", "A .tmx to check instead of the active map")},
                                     {"limit", T("integer", "Max issues listed, default 2000")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        QJsonArray issues;
        QString checked;
        if (p.contains(L("path"))) {
            const QString path = QFileInfo(stringParam(p, "path")).absoluteFilePath();
            if (!QFileInfo::exists(path))
                throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(path)));
            TmxMapReader reader;
            Map *map = reader.read(path);
            if (!map)
                throw Error(InternalError, reader.errorString());
            const bool adjacent = Preferences::instance()->showAdjacentMaps();
            Preferences::instance()->setShowAdjacentMaps(false);
            QScopedPointer<MapDocument> doc(new MapDocument(map, path));
            Preferences::instance()->setShowAdjacentMaps(adjacent);
            issues = checkMapDocument(doc.data());
            checked = path;
        } else {
            MapDocument *doc = requireDoc();
            issues = checkMapDocument(doc);
            checked = doc->fileName();
        }
        const int limit = qBound(1, intParam(p, "limit", 2000), 100000);
        QJsonArray listed;
        for (int i = 0; i < issues.size() && i < limit; ++i)
            listed.append(issues.at(i));
        QJsonObject r;
        r.insert(L("path"), QDir::toNativeSeparators(checked));
        r.insert(L("issues"), listed);
        r.insert(L("total"), issues.size());
        r.insert(L("truncated"), issues.size() > listed.size());
        return r;
    });

    s->addMethod(L("select.unknownWalls"), L("Select wall tiles that BuildingTiles.txt does not know (Select Unknown Walls). Undoable selection change."), true,
                 schemaObject(props({{"level", T("integer", "Default the current level")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"select", T("boolean", "Change the selection, default true")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QRect bounds = regionParam(doc, p, "rect");
        RoomDefecator rd(doc->map(), intParam(p, "level", doc->currentLevel()), bounds);
        QRegion unknown;
        if (rd.mLayerWalls) {
            QSet<Tile*> tiles = rd.mWestWallTiles + rd.mNorthWallTiles;
            tiles += rd.mSouthEastWallTiles;
            bounds &= rd.mLayerWalls->bounds();
            for (int y = bounds.top(); y <= bounds.bottom(); y++) {
                for (int x = bounds.left(); x <= bounds.right(); x++) {
                    Tile *tile = rd.mLayerWalls->cellAt(x, y).tile;
                    if (tile && !tiles.contains(tile))
                        unknown += QRect(x, y, 1, 1);
                    else if (!tile && rd.mLayerWalls2 && rd.mLayerWalls2->contains(x, y)) {
                        tile = rd.mLayerWalls2->cellAt(x, y).tile;
                        if (tile && !tiles.contains(tile))
                            unknown += QRect(x, y, 1, 1);
                    }
                }
            }
        }
        if (!ctx.dryRun && boolParam(p, "select", true) && !unknown.isEmpty())
            doc->undoStack()->push(new ChangeTileSelection(doc, unknown));
        QJsonObject r = regionJson(unknown);
        r.insert(L("hasWallsLayer"), rd.mLayerWalls != nullptr);
        if (ctx.dryRun)
            r.insert(L("dryRun"), true);
        return r;
    });
}

QImage gridDiffImage(const Grid &a, const Grid &b, int cell, int *changed, QRect *bounds, QJsonArray *cells)
{
    const int w = a.rect.width(), h = a.rect.height();
    QImage image(w * cell, h * cell, QImage::Format_ARGB32);
    image.fill(QColor(255, 255, 255));
    QPainter painter(&image);
    QSet<QString> names;
    for (const QString &k : a.layers.keys()) names.insert(k);
    for (const QString &k : b.layers.keys()) names.insert(k);
    *changed = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            bool any = false, diff = false;
            QJsonObject layersChanged;
            for (const QString &n : names) {
                const int ia = a.layers.contains(n) ? a.layers.value(n).at(y * w + x) : 0;
                const int ib = b.layers.contains(n) ? b.layers.value(n).at(y * w + x) : 0;
                const QString ta = ia > 0 ? a.palette.at(ia) : QString();
                const QString tb = ib > 0 ? b.palette.at(ib) : QString();
                if (ia < 0 || ib < 0)
                    continue;
                any |= !ta.isEmpty() || !tb.isEmpty();
                if (ta != tb) {
                    diff = true;
                    QJsonObject ch;
                    ch.insert(L("before"), ta);
                    ch.insert(L("after"), tb);
                    layersChanged.insert(n, ch);
                }
            }
            QColor color = diff ? QColor(230, 30, 30) : any ? QColor(150, 150, 150) : QColor(255, 255, 255);
            painter.fillRect(x * cell, y * cell, cell, cell, color);
            if (diff) {
                ++*changed;
                *bounds |= QRect(a.rect.x() + x, a.rect.y() + y, 1, 1);
                if (cells->size() < 1000) {
                    QJsonObject c;
                    c.insert(L("x"), a.rect.x() + x);
                    c.insert(L("y"), a.rect.y() + y);
                    c.insert(L("layers"), layersChanged);
                    cells->append(c);
                }
            }
        }
    }
    return image;
}

void registerViewMethods(Server *s)
{
    s->addMethod(L("view.diff"),
                 L("Compare before/after: two PNGs (e.g. from view.capture) or two snapshots (tile.snapshot). "
                   "Returns a PNG with the changes in red, plus the changed area."), false,
                 schemaObject(props({{"before", T("string", "PNG path, snapshot object, or snapshot .json path")},
                                     {"after", T("string", "Same kind as before")},
                                     {"path", T("string", "Write the diff PNG here instead of returning base64")},
                                     {"threshold", T("integer", "PNG mode: per-channel difference that counts as a change, default 24")},
                                     {"cell", T("integer", "Snapshot mode: pixels per tile, default 8")}}),
                              req({"before", "after"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const QJsonValue bv = p.value(L("before")), av = p.value(L("after"));
        const bool images = bv.isString() && av.isString()
                && !bv.toString().endsWith(QLatin1String(".json"), Qt::CaseInsensitive)
                && !av.toString().endsWith(QLatin1String(".json"), Qt::CaseInsensitive);
        QJsonObject r;
        if (images) {
            QImage before(bv.toString()), after(av.toString());
            if (before.isNull())
                throw Error(NotFound, QStringLiteral("Could not read %1").arg(QDir::toNativeSeparators(bv.toString())));
            if (after.isNull())
                throw Error(NotFound, QStringLiteral("Could not read %1").arg(QDir::toNativeSeparators(av.toString())));
            before = before.convertToFormat(QImage::Format_ARGB32);
            after = after.convertToFormat(QImage::Format_ARGB32);
            const int w = qMin(before.width(), after.width()), h = qMin(before.height(), after.height());
            const int threshold = intParam(p, "threshold", 24);
            QImage out(after.width(), after.height(), QImage::Format_ARGB32);
            int changed = 0;
            QRect bounds;
            for (int y = 0; y < after.height(); ++y) {
                const QRgb *srcA = reinterpret_cast<const QRgb*>(after.constScanLine(y));
                const QRgb *srcB = y < before.height() ? reinterpret_cast<const QRgb*>(before.constScanLine(y)) : nullptr;
                QRgb *dst = reinterpret_cast<QRgb*>(out.scanLine(y));
                for (int x = 0; x < after.width(); ++x) {
                    const QRgb c = srcA[x];
                    bool diff = x >= w || y >= h;
                    if (!diff && srcB) {
                        const QRgb o = srcB[x];
                        diff = qAbs(qRed(c) - qRed(o)) > threshold || qAbs(qGreen(c) - qGreen(o)) > threshold
                                || qAbs(qBlue(c) - qBlue(o)) > threshold || qAbs(qAlpha(c) - qAlpha(o)) > threshold;
                    }
                    if (diff) {
                        dst[x] = qRgb(255, 0, 0);
                        ++changed;
                        bounds |= QRect(x, y, 1, 1);
                    } else {
                        const int g = (qGray(c) + 255 * 2) / 3;
                        dst[x] = qRgba(g, g, g, 255);
                    }
                }
            }
            r = imageResult(out, p.value(L("path")).toString());
            r.insert(L("mode"), L("image"));
            r.insert(L("changedPixels"), changed);
            r.insert(L("sizeMismatch"), before.size() != after.size());
            if (!bounds.isEmpty())
                r.insert(L("bounds"), rectJson(bounds));
            return r;
        }
        const Grid a = gridFromValue(bv), b = gridFromValue(av);
        if (a.rect != b.rect)
            throw Error(InvalidParams, QStringLiteral("Snapshots cover different rects"));
        const int cell = qBound(1, intParam(p, "cell", 8), 64);
        int changed = 0;
        QRect bounds;
        QJsonArray cells;
        const QImage image = gridDiffImage(a, b, cell, &changed, &bounds, &cells);
        r = imageResult(image, p.value(L("path")).toString());
        r.insert(L("mode"), L("snapshot"));
        r.insert(L("changedTiles"), changed);
        r.insert(L("cells"), cells);
        if (!bounds.isEmpty())
            r.insert(L("bounds"), rectJson(bounds));
        return r;
    });

    s->addMethod(L("view.changed"), L("Bounding rect of the last edit made through the API (what view.capture region:\"changed\" frames)."), false,
                 QJsonObject(), [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonObject r;
        const QRect rect = lastEditRect();
        r.insert(L("empty"), rect.isEmpty());
        if (!rect.isEmpty()) {
            r.insert(L("rect"), rectJson(rect));
            r.insert(L("level"), lastEditLevel());
        }
        return r;
    });
}

void registerPackMethods(Server *s)
{
    s->addMethod(L("pack.create"), L("Create a .pack (no dialog) from folders of images: tilesheets (cut into tiles, named sheet_N) "
                                     "or single images. Same as Tools > Create .pack. Writes the file; not undoable."), false,
                 schemaObject(props({{"pack", T("string", "Output .pack (absolute)")},
                                     {"inputs", T("array", "[{path, tilesheets:true, tileW:128, tileH:256}, ...] or folder strings")},
                                     {"pageSize", T("integer", "512, 1024 (default), 2048, 4096 or 8192")},
                                     {"scale50", T("boolean", "Pack at half size (1x pack from 2x images)")},
                                     {"tileDefs", T("array", ".tiles files that decide tile offsets (default the app's)")}}),
                              req({"pack", "inputs"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        TexturePackSettings settings;
        settings.mPackFileName = QDir::fromNativeSeparators(p.value(L("pack")).toString().trimmed());
        if (settings.mPackFileName.isEmpty() || QFileInfo(settings.mPackFileName).isRelative())
            throw Error(InvalidParams, QStringLiteral("pack must be an absolute path"));
        if (!settings.mPackFileName.endsWith(L(".pack"), Qt::CaseInsensitive))
            settings.mPackFileName += L(".pack");
        for (const QJsonValue &v : p.value(L("inputs")).toArray()) {
            TexturePackSettings::Directory d;
            const QJsonObject o = v.isString() ? QJsonObject{{L("path"), v.toString()}} : v.toObject();
            d.mPath = QDir::fromNativeSeparators(o.value(L("path")).toString().trimmed());
            if (d.mPath.isEmpty() || !QFileInfo(d.mPath).isDir())
                throw Error(NotFound, QStringLiteral("Input folder not found: %1").arg(QDir::toNativeSeparators(d.mPath)));
            d.mImagesAreTilesheets = o.value(L("tilesheets")).toBool(true);
            d.mCustomTileSize = QSize(o.value(L("tileW")).toInt(0), o.value(L("tileH")).toInt(0));
            settings.mInputImageDirectories += d;
        }
        if (settings.mInputImageDirectories.isEmpty())
            throw Error(InvalidParams, QStringLiteral("inputs is empty"));
        const int page = p.value(L("pageSize")).toInt(1024);
        if (page != 512 && page != 1024 && page != 2048 && page != 4096 && page != 8192)
            throw Error(InvalidParams, QStringLiteral("pageSize must be 512, 1024, 2048, 4096 or 8192"));
        settings.mOutputImageSize = QSize(page, page);
        settings.mScale50 = p.value(L("scale50")).toBool(false);
        settings.padding = 2;
        for (const QJsonValue &v : p.value(L("tileDefs")).toArray())
            settings.mTileDefFiles += QDir::fromNativeSeparators(v.toString());
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Pack %1 folder(s) into %2").arg(settings.mInputImageDirectories.size())
                                .arg(QDir::toNativeSeparators(settings.mPackFileName)));
        QDir().mkpath(QFileInfo(settings.mPackFileName).absolutePath());
        TexturePacker packer;
        if (!packer.pack(settings))
            throw Error(InternalError, QStringLiteral("Could not create the .pack: %1").arg(packer.errorString()));
        QJsonObject r;
        r.insert(L("pack"), QDir::toNativeSeparators(settings.mPackFileName));
        r.insert(L("bytes"), double(QFileInfo(settings.mPackFileName).size()));
        return r;
    });
}

}

namespace PzBridge {

void registerDataMethods(Server *s)
{
    registerLayerMethods(s);
    registerTilesetMethods(s);
    registerTileMethods(s);
    registerStampMethods(s);
    registerRoomDefMethods(s);
    registerObjectMethods(s);
    registerLotMethods(s);
    registerLuaMethods(s);
    registerPropsMethods(s);
    registerMapMethods(s);
    registerCheckMethods(s);
    registerViewMethods(s);
    registerPackMethods(s);
}

QImage captureChangedView(const QJsonObject &params)
{
    MapDocument *doc = docs()->currentDocument();
    MapView *view = docs()->currentMapView();
    if (!doc || !view)
        return QImage();
    QRect rect = lastEditRect() & mapRect(doc);
    if (rect.isEmpty())
        rect = mapRect(doc);
    int level = lastEditLevel();
    if (params.contains(L("level")))
        level = params.value(L("level")).toInt();
    if (level < 0)
        level = doc->currentLevel();
    if (level != doc->currentLevel())
        doc->setCurrentLevel(level);
    const int margin = qMax(0, params.value(L("margin")).toInt(2));
    rect.adjust(-margin, -margin, margin, margin);
    MapRenderer *renderer = doc->renderer();
    const int tall = (128 - 32) * (renderer->is2x() ? 2 : 1);
    const QRectF scene = QRectF(renderer->boundingRect(rect, level)).adjusted(0, -tall, 0, 0);
    const QSize vp = view->viewport()->size();
    if (scene.width() > 0 && scene.height() > 0 && vp.width() > 0 && vp.height() > 0) {
        qreal scale = qMin(vp.width() / scene.width(), vp.height() / scene.height()) * 0.95;
        scale = qBound(qreal(0.0625), scale, qreal(4.0));
        view->zoomable()->setScale(scale);
    }
    view->centerOn(scene.center());
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    const QImage full = view->viewport()->grab().toImage();
    const QRect crop = view->mapFromScene(scene).boundingRect() & QRect(QPoint(), full.size());
    if (crop.isEmpty() || params.value(L("crop")).toBool(true) == false)
        return full;
    return full.copy(crop);
}

}
