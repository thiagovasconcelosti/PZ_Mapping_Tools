#include "tilezedground.h"
#include "tilezedbridgeutil.h"

#include "pzbridgeserver.h"

#include "bmpblender.h"
#include "bmptool.h"
#include "curbtool.h"
#include "edgetool.h"
#include "erasetiles.h"
#include "fencetool.h"
#include "mapcomposite.h"
#include "mapdocument.h"
#include "preferences.h"
#include "tilemetainfomgr.h"

#include "BuildingEditor/buildingtiles.h"
#include "BuildingEditor/simplefile.h"

#include "map.h"
#include "maplevel.h"
#include "tile.h"
#include "tilelayer.h"
#include "tileset.h"

#include "../portablesettings.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QMap>
#include <QPainter>
#include <QPolygonF>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QRegion>
#include <QSet>
#include <QUndoStack>
#include <QtMath>

#include <algorithm>
#include <memory>
#include <vector>

using namespace Tiled;
using namespace Tiled::Internal;
using namespace PzBridge;
using namespace PzBridge::TileZedUtil;

namespace {

typedef BuildingEditor::BuildingTilesMgr BTMgr;

inline quint64 cellKey(int x, int y)
{
    return (quint64(quint32(x)) << 32) | quint64(quint32(y));
}

inline QPoint keyCell(quint64 k)
{
    return QPoint(int(qint32(quint32(k >> 32))), int(qint32(quint32(k & 0xffffffffu))));
}

QString normalized(const QString &s)
{
    QString out;
    for (const QChar c : s) {
        if (c.isLetterOrNumber())
            out += c.toLower();
    }
    return out;
}

template <typename T>
struct Owned
{
    QList<T*> list;
    ~Owned() { qDeleteAll(list); }
};


QStringList configCandidates(const QString &name)
{
    QStringList result;
    auto add = [&result](const QString &path) {
        if (path.isEmpty() || !QFileInfo::exists(path))
            return;
        const QString abs = QFileInfo(path).absoluteFilePath();
        if (!result.contains(abs))
            result << abs;
    };
    add(Preferences::instance()->configPath(name));
    const QString shared = PortableSettings::sharedConfigurationPath();
    if (!shared.isEmpty())
        add(QDir(shared).filePath(name));
    add(Preferences::instance()->appConfigPath(name));
    return result;
}

QString configFile(const QString &name)
{
    const QStringList list = configCandidates(name);
    if (list.isEmpty())
        throw Error(NotFound, QStringLiteral("%1 was not found in the configuration folder").arg(name));
    return list.first();
}

template <typename Style, typename File>
void readStyles(const QString &txtName, Owned<Style> &out,
                bool (File::*read)(const QString &), QList<Style*> (File::*take)())
{
    const QStringList paths = QStringList()
            << Preferences::instance()->configPath(txtName)
            << Preferences::instance()->appConfigPath(txtName);
    QStringList seen;
    for (const QString &path : paths) {
        if (!QFileInfo::exists(path))
            continue;
        const QString abs = QFileInfo(path).absoluteFilePath();
        if (seen.contains(abs))
            continue;
        seen << abs;
        File file;
        if (!(file.*read)(abs))
            throw Error(InternalError, QStringLiteral("Error reading %1: %2").arg(QDir::toNativeSeparators(abs), file.errorString()));
        out.list += (file.*take)();
    }
    if (out.list.isEmpty())
        throw Error(NotFound, QStringLiteral("No styles found in %1").arg(txtName));
}

template <typename Style>
Style *findStyle(const QList<Style*> &styles, const QString &name, const char *txtName)
{
    if (name.isEmpty())
        return styles.first();
    for (Style *s : styles)
        if (s->mLabel.compare(name, Qt::CaseInsensitive) == 0)
            return s;
    const QString n = normalized(name);
    for (Style *s : styles)
        if (normalized(s->mLabel) == n)
            return s;
    QStringList labels;
    for (Style *s : styles)
        labels << s->mLabel;
    throw Error(NotFound, QStringLiteral("Unknown style '%1' in %2. Available: %3")
                .arg(name, QString::fromLatin1(txtName), labels.join(QStringLiteral(", "))));
}


QPointF pointParam(const QJsonValue &v, const QString &what)
{
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() >= 2 && a.at(0).isDouble() && a.at(1).isDouble())
            return QPointF(a.at(0).toDouble(), a.at(1).toDouble());
    } else if (v.isObject()) {
        const QJsonObject o = v.toObject();
        if (o.value(L("x")).isDouble() && o.value(L("y")).isDouble())
            return QPointF(o.value(L("x")).toDouble(), o.value(L("y")).toDouble());
    }
    throw Error(InvalidParams, QStringLiteral("%1 must be [x, y]").arg(what));
}

QPoint intPoint(const QJsonValue &v, const QString &what)
{
    const QPointF f = pointParam(v, what);
    if (f.x() != qFloor(f.x()) || f.y() != qFloor(f.y()))
        throw Error(InvalidParams, QStringLiteral("%1 must have whole-number coordinates").arg(what));
    return QPoint(int(f.x()), int(f.y()));
}

QVector<QPoint> intPath(const QJsonObject &p, const char *key, int minPoints)
{
    QVector<QPoint> path;
    const QJsonArray a = p.value(L(key)).toArray();
    for (int i = 0; i < a.size(); ++i)
        path << intPoint(a.at(i), QStringLiteral("%1[%2]").arg(L(key)).arg(i));
    if (path.size() < minPoints)
        throw Error(InvalidParams, QStringLiteral("%1 needs at least %2 points").arg(L(key)).arg(minPoints));
    return path;
}

QStringList tileListParam(const QJsonObject &p, const QStringList &fallback = QStringList())
{
    QStringList tiles;
    if (p.value(L("tile")).isString() && !p.value(L("tile")).toString().isEmpty())
        tiles << p.value(L("tile")).toString();
    for (const QJsonValue &v : p.value(L("tiles")).toArray())
        if (!v.toString().isEmpty())
            tiles << v.toString();
    if (tiles.isEmpty())
        tiles = fallback;
    return tiles;
}

QJsonArray pointsJson(const QVector<QPoint> &pts, int limit = 64)
{
    QJsonArray a;
    for (int i = 0; i < pts.size() && i < limit; ++i)
        a.append(QJsonArray{pts.at(i).x(), pts.at(i).y()});
    return a;
}

int regionArea(const QRegion &r)
{
    int n = 0;
    for (const QRect &rc : r)
        n += rc.width() * rc.height();
    return n;
}

QJsonObject rectJson(const QRect &r)
{
    QJsonObject o;
    o.insert(L("x"), r.x()); o.insert(L("y"), r.y());
    o.insert(L("w"), r.width()); o.insert(L("h"), r.height());
    return o;
}

QString levelLayer(int level, const char *name)
{
    return QStringLiteral("%1_%2").arg(level).arg(L(name));
}


QVector<QPoint> bresenham(QPoint a, QPoint b)
{
    QVector<QPoint> out;
    int x0 = a.x(), y0 = a.y();
    const int x1 = b.x(), y1 = b.y();
    const int dx = qAbs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    const int dy = -qAbs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        out << QPoint(x0, y0);
        if (x0 == x1 && y0 == y1)
            break;
        const int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    return out;
}

QVector<QPoint> scanPolygon(const QPolygonF &poly, qreal offset)
{
    QVector<QPoint> out;
    if (poly.size() < 3)
        return out;
    const QRectF b = poly.boundingRect();
    const int y0 = qFloor(b.top() - offset) - 1, y1 = qCeil(b.bottom() - offset) + 1;
    for (int y = y0; y <= y1; ++y) {
        const qreal sy = y + offset;
        QVector<qreal> xs;
        for (int i = 0; i < poly.size(); ++i) {
            const QPointF p = poly.at(i), q = poly.at((i + 1) % poly.size());
            if ((p.y() <= sy && q.y() > sy) || (q.y() <= sy && p.y() > sy))
                xs << p.x() + (sy - p.y()) * (q.x() - p.x()) / (q.y() - p.y());
        }
        std::sort(xs.begin(), xs.end());
        for (int i = 0; i + 1 < xs.size(); i += 2) {
            const int xa = qCeil(xs.at(i) - offset - 1e-9), xb = qFloor(xs.at(i + 1) - offset + 1e-9);
            for (int x = xa; x <= xb; ++x)
                out << QPoint(x, y);
        }
    }
    return out;
}

QVector<QPoint> rasterCellPolygon(const QVector<QPoint> &pts, bool fill)
{
    QSet<quint64> seen;
    QVector<QPoint> out;
    auto add = [&](const QPoint &c) {
        const quint64 k = cellKey(c.x(), c.y());
        if (!seen.contains(k)) { seen.insert(k); out << c; }
    };
    for (int i = 0; i < pts.size(); ++i) {
        if (pts.size() == 1) { add(pts.first()); break; }
        if (i + 1 == pts.size() && pts.size() < 3)
            break;
        for (const QPoint &c : bresenham(pts.at(i), pts.at((i + 1) % pts.size())))
            add(c);
    }
    if (fill && pts.size() >= 3) {
        QPolygonF poly;
        for (const QPoint &c : pts)
            poly << QPointF(c);
        for (const QPoint &c : scanPolygon(poly, 0))
            add(c);
    }
    return out;
}

QRegion cellsRegion(const QVector<QPoint> &cells)
{
    QMap<int, QVector<int>> rows;
    for (const QPoint &c : cells)
        rows[c.y()] << c.x();
    QRegion r;
    for (auto it = rows.begin(); it != rows.end(); ++it) {
        QVector<int> xs = it.value();
        std::sort(xs.begin(), xs.end());
        int start = xs.first(), prev = xs.first();
        for (int i = 1; i <= xs.size(); ++i) {
            if (i < xs.size() && (xs.at(i) == prev || xs.at(i) == prev + 1)) {
                prev = xs.at(i);
                continue;
            }
            r += QRect(start, it.key(), prev - start + 1, 1);
            if (i < xs.size())
                start = prev = xs.at(i);
        }
    }
    return r;
}

void checkRegion(MapDocument *doc, const QRegion &r)
{
    const QRect bounds(QPoint(), doc->map()->size());
    for (const QRect &rc : r)
        if (!bounds.contains(rc))
            checkRect(doc, rc.x(), rc.y(), rc.width(), rc.height());
}

QRect rectParam(const QJsonValue &v, const QString &what)
{
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() == 4)
            return QRect(a.at(0).toInt(), a.at(1).toInt(), a.at(2).toInt(), a.at(3).toInt());
    } else if (v.isObject()) {
        const QJsonObject o = v.toObject();
        if (o.contains(L("x")) && o.contains(L("y")) && o.contains(L("w")) && o.contains(L("h")))
            return QRect(o.value(L("x")).toInt(), o.value(L("y")).toInt(),
                         o.value(L("w")).toInt(), o.value(L("h")).toInt());
    }
    throw Error(InvalidParams, QStringLiteral("%1 must be {x, y, w, h}").arg(what));
}

QRegion regionParam(MapDocument *doc, const QJsonObject &p)
{
    if (p.value(L("region")).isObject())
        return regionParam(doc, p.value(L("region")).toObject());
    QRegion r;
    bool given = false;
    if (p.contains(L("w")) || p.contains(L("h"))) {
        const QRect rc(intParam(p, "x"), intParam(p, "y"), intParam(p, "w"), intParam(p, "h"));
        checkRect(doc, rc.x(), rc.y(), rc.width(), rc.height());
        r += rc;
        given = true;
    }
    if (p.contains(L("rect"))) {
        const QRect rc = rectParam(p.value(L("rect")), QStringLiteral("rect"));
        checkRect(doc, rc.x(), rc.y(), rc.width(), rc.height());
        r += rc;
        given = true;
    }
    const QJsonArray rects = p.value(L("rects")).toArray();
    for (int i = 0; i < rects.size(); ++i) {
        const QRect rc = rectParam(rects.at(i), QStringLiteral("rects[%1]").arg(i));
        checkRect(doc, rc.x(), rc.y(), rc.width(), rc.height());
        r += rc;
        given = true;
    }
    if (p.contains(L("polygon"))) {
        const QVector<QPoint> pts = intPath(p, "polygon", 3);
        r += cellsRegion(rasterCellPolygon(pts, true));
        given = true;
    }
    if (p.contains(L("cells"))) {
        const QVector<QPoint> pts = intPath(p, "cells", 1);
        r += cellsRegion(pts);
        given = true;
    }
    if (given && r.isEmpty())
        throw Error(InvalidParams, QStringLiteral("The region is empty"));
    checkRegion(doc, r);
    return r;
}

QRegion requireRegion(MapDocument *doc, const QJsonObject &p)
{
    const QRegion r = regionParam(doc, p);
    if (r.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Give a region: x/y/w/h, rect, rects, polygon or cells"));
    return r;
}

QRegion regionOrMap(MapDocument *doc, const QJsonObject &p)
{
    const QRegion r = regionParam(doc, p);
    return r.isEmpty() ? QRegion(QRect(QPoint(), doc->map()->size())) : r;
}


TileLayer *findTileLayer(Map *map, const QString &name)
{
    for (Layer *layer : map->layers()) {
        TileLayer *tl = layer->asTileLayer();
        if (tl && (tl->nameWithPrefix() == name || tl->name() == name))
            return tl;
    }
    return nullptr;
}

TileLayer *requireTileLayer(Map *map, const QString &name)
{
    if (TileLayer *tl = findTileLayer(map, name))
        return tl;
    throw Error(NotFound, QStringLiteral("Tile layer not found: %1").arg(name));
}

class TileResolver
{
public:
    explicit TileResolver(Map *map) : mMap(map)
    {
        for (Tileset *ts : map->tilesets())
            if (ts)
                mTilesets.insert(ts->name(), ts);
    }

    Tile *resolve(const QString &name, Tile *missing = nullptr)
    {
        if (name.trimmed().isEmpty())
            return missing;
        QString tilesetName;
        int index = -1;
        if (!BTMgr::parseTileName(name.trimmed(), tilesetName, index))
            throw Error(InvalidParams, QStringLiteral("Bad tile name '%1'").arg(name));
        if (Tileset *ts = mTilesets.value(tilesetName)) {
            Tile *t = ts->tileAt(index);
            if (!t)
                throw Error(NotFound, QStringLiteral("Tile %1 is past the end of tileset %2").arg(name, tilesetName));
            return t;
        }
        const QString key = BTMgr::nameForTile(tilesetName, index);
        if (Tile *t = mStandIns.value(key))
            return t;
        if (!TileMetaInfoMgr::instance()->tileset(tilesetName))
            throw Error(NotFound, QStringLiteral("Unknown tileset '%1' (tile %2)").arg(tilesetName, name));
        mStorage.emplace_back(new int(0));
        Tile *t = reinterpret_cast<Tile*>(mStorage.back().get());
        mStandIns.insert(key, t);
        mStandInNames.insert(t, key);
        return t;
    }

    QString name(Tile *t) const
    {
        if (!t || t == reinterpret_cast<Tile*>(quintptr(-1)))
            return QString();
        if (mStandInNames.contains(t))
            return mStandInNames.value(t);
        return BTMgr::nameForTile(t);
    }

private:
    Map *mMap;
    QHash<QString, Tileset*> mTilesets;
    QHash<QString, Tile*> mStandIns;
    QHash<Tile*, QString> mStandInNames;
    std::vector<std::unique_ptr<int>> mStorage;
};

class Canvas
{
public:
    Canvas(MapDocument *doc, TileResolver *res) : mDoc(doc), mRes(res) {}

    QString key(const QString &layer) const
    {
        if (TileLayer *tl = findTileLayer(mDoc->map(), layer))
            return tl->nameWithPrefix();
        return layer;
    }

    bool contains(int x, int y) const
    {
        return x >= 0 && y >= 0 && x < mDoc->map()->width() && y < mDoc->map()->height();
    }

    Tile *at(const QString &layer, int x, int y) const
    {
        if (!contains(x, y))
            return nullptr;
        const QString k = key(layer);
        auto it = mEdits.constFind(k);
        if (it != mEdits.constEnd()) {
            auto c = it.value().constFind(cellKey(x, y));
            if (c != it.value().constEnd())
                return c.value();
        }
        TileLayer *tl = findTileLayer(mDoc->map(), k);
        if (!tl)
            return nullptr;
        const QPoint local(x - tl->x(), y - tl->y());
        return tl->contains(local) ? tl->cellAt(local).tile : nullptr;
    }

    void set(const QString &layer, int x, int y, Tile *tile)
    {
        if (!contains(x, y))
            return;
        const QString k = key(layer);
        if (!mOrder.contains(k))
            mOrder << k;
        mEdits[k].insert(cellKey(x, y), tile);
    }

    int count() const
    {
        int n = 0;
        for (const auto &h : mEdits)
            n += h.size();
        return n;
    }

    QStringList missingLayers() const
    {
        QStringList out;
        for (const QString &k : mOrder)
            if (!findTileLayer(mDoc->map(), k))
                out << k;
        return out;
    }

    QRect bounds() const
    {
        QRect r;
        for (const auto &h : mEdits)
            for (auto it = h.constBegin(); it != h.constEnd(); ++it)
                r |= QRect(keyCell(it.key()), QSize(1, 1));
        return r;
    }

    QJsonObject summary() const
    {
        QJsonObject perLayer;
        for (const QString &k : mOrder) {
            int set = 0, erased = 0;
            for (Tile *t : mEdits.value(k))
                (t ? set : erased)++;
            QJsonObject o;
            o.insert(L("set"), set);
            o.insert(L("erased"), erased);
            perLayer.insert(k, o);
        }
        QJsonObject r;
        r.insert(L("tiles"), count());
        r.insert(L("layers"), perLayer);
        const QStringList missing = missingLayers();
        if (!missing.isEmpty())
            r.insert(L("layersAdded"), QJsonArray::fromStringList(missing));
        if (!bounds().isEmpty())
            r.insert(L("bounds"), rectJson(bounds()));
        return r;
    }

    void apply(const QString &undoText)
    {
        if (mEdits.isEmpty())
            return;
        QString code;
        code.reserve(count() * 40 + 512);
        code += QLatin1String(
            "local L = {}\n"
            "local function lay(n) local l = L[n]\n"
            "  if l == nil then\n"
            "    local f = layerNamed(n)\n"
            "    if f == nil then f = map:newTileLayer(n); map:addLayer(f) end\n"
            "    l = f:asTileLayer()\n"
            "    if l == nil then error('not a tile layer: ' .. n) end\n"
            "    L[n] = l\n"
            "  end\n"
            "  return l end\n"
            "local function put(n, x, y, t) local l = lay(n); if t == '' then l:clearTile(x, y) else setTileChecked(l, x, y, t) end end\n");
        for (const QString &k : mOrder) {
            const QString lq = luaQuote(k);
            code += QStringLiteral("local n = %1\n").arg(lq);
            const auto &h = mEdits.value(k);
            for (auto it = h.constBegin(); it != h.constEnd(); ++it) {
                const QPoint c = keyCell(it.key());
                code += QStringLiteral("put(n,%1,%2,%3)\n").arg(c.x()).arg(c.y()).arg(luaQuote(mRes->name(it.value())));
            }
        }
        runLua(mDoc, code, true, undoText);
    }

private:
    MapDocument *mDoc;
    TileResolver *mRes;
    QHash<QString, QHash<quint64, Tile*>> mEdits;
    QStringList mOrder;
};

QString pickTile(const QStringList &tiles, quint32 seed, int x, int y)
{
    if (tiles.size() == 1)
        return tiles.first();
    QRandomGenerator g(seed * 2654435761u ^ quint32(x) * 73856093u ^ quint32(y) * 19349663u);
    return tiles.at(int(g.bounded(quint32(tiles.size()))));
}


void pushNoBlend(MapDocument *doc, const QMap<QString, QRegion> &noBlendRgn, bool on = true)
{
    for (auto it = noBlendRgn.constBegin(); it != noBlendRgn.constEnd(); ++it) {
        const QRegion rgn = it.value();
        if (rgn.isEmpty())
            continue;
        const QRect r = rgn.boundingRect();
        MapNoBlend *noBlend = doc->map()->noBlend(it.key());
        MapNoBlend bits = noBlend->copy(rgn);
        for (const QRect &rc : rgn)
            for (int y = rc.top(); y <= rc.bottom(); ++y)
                for (int x = rc.left(); x <= rc.right(); ++x)
                    bits.set(x - r.x(), y - r.y(), on);
        doc->undoStack()->push(new PaintNoBlend(doc, noBlend, bits, rgn));
    }
}

QJsonObject regionsJson(const QMap<QString, QRegion> &m)
{
    QJsonObject o;
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
        if (!it.value().isEmpty())
            o.insert(it.key(), regionArea(it.value()));
    return o;
}


class SetBmpRules : public QUndoCommand
{
public:
    SetBmpRules(MapDocument *doc, const QString &fileName,
                const QList<BmpAlias*> &aliases, const QList<BmpRule*> &rules)
        : QUndoCommand(QCoreApplication::translate("Undo Commands", "Change BMP Settings (Rules.txt)"))
        , mDoc(doc), mFileName(fileName), mAliases(aliases), mRules(rules)
    {}
    ~SetBmpRules() override { qDeleteAll(mAliases); qDeleteAll(mRules); }
    void undo() override { swap(); }
    void redo() override { swap(); }
private:
    void swap()
    {
        const QString oldFile = mDoc->map()->bmpSettings()->rulesFile();
        QList<BmpAlias*> oldAliases = mDoc->map()->bmpSettings()->aliasesCopy();
        QList<BmpRule*> oldRules = mDoc->map()->bmpSettings()->rulesCopy();
        mDoc->setBmpRulesAndAliases(mFileName, mAliases, mRules);
        mAliases = oldAliases;
        mRules = oldRules;
        mFileName = oldFile;
    }
    MapDocument *mDoc;
    QString mFileName;
    QList<BmpAlias*> mAliases;
    QList<BmpRule*> mRules;
};

class SetBmpBlends : public QUndoCommand
{
public:
    SetBmpBlends(MapDocument *doc, const QString &fileName, const QList<BmpBlend*> &blends)
        : QUndoCommand(QCoreApplication::translate("Undo Commands", "Change BMP Settings (Blends.txt)"))
        , mDoc(doc), mFileName(fileName), mBlends(blends)
    {}
    ~SetBmpBlends() override { qDeleteAll(mBlends); }
    void undo() override { swap(); }
    void redo() override { swap(); }
private:
    void swap()
    {
        const QString oldFile = mDoc->map()->bmpSettings()->blendsFile();
        QList<BmpBlend*> oldBlends = mDoc->map()->bmpSettings()->blendsCopy();
        mDoc->setBmpBlends(mFileName, mBlends);
        mBlends = oldBlends;
        mFileName = oldFile;
    }
    MapDocument *mDoc;
    QString mFileName;
    QList<BmpBlend*> mBlends;
};

class SetBmpRands : public QUndoCommand
{
public:
    SetBmpRands(MapDocument *doc, int bmpIndex, const QRegion &region, quint32 seed)
        : QUndoCommand(QCoreApplication::translate("Undo Commands", "Change BMP Variation"))
        , mDoc(doc), mIndex(bmpIndex), mRegion(region)
        , mOld(doc->map()->bmp(bmpIndex).rands()), mNew(mOld)
    {
        for (const QRect &r : region) {
            for (int y = r.top(); y <= r.bottom(); ++y) {
                for (int x = r.left(); x <= r.right(); ++x) {
                    if (x >= mNew.size() || y >= mNew.at(x).size())
                        continue;
                    QRandomGenerator g(seed * 2654435761u ^ quint32(x) * 73856093u ^ quint32(y) * 19349663u);
                    mNew[x][y] = g.generate();
                }
            }
        }
    }
    void undo() override { set(mOld); }
    void redo() override { set(mNew); }
private:
    void set(const MapRands &rands)
    {
        mDoc->swapBmpRands(mIndex, rands);
        mDoc->mapComposite()->bmpBlender()->markDirty(mRegion);
        mDoc->emitBmpPainted(mIndex, mRegion);
    }
    MapDocument *mDoc;
    int mIndex;
    QRegion mRegion;
    MapRands mOld;
    MapRands mNew;
};

struct BmpRulesView
{
    QList<BmpAlias*> aliases;
    QList<BmpRule*> rules;
    QList<BmpBlend*> blends;
    QString source;
    bool rulesLoaded = false;
    bool blendsLoaded = false;
    Owned<BmpAlias> ownAliases;
    Owned<BmpRule> ownRules;
    Owned<BmpBlend> ownBlends;

    QStringList aliasTiles(const QString &name) const
    {
        for (BmpAlias *a : aliases)
            if (a->name == name)
                return a->tiles;
        return QStringList();
    }

    QStringList ruleTiles(const BmpRule *rule) const
    {
        QStringList out;
        for (const QString &t : rule->tileChoices) {
            const QStringList a = aliasTiles(t);
            if (!a.isEmpty())
                out += a;
            else if (t.contains(QLatin1Char('_')))
                out << t;
        }
        return out;
    }
};

void loadBmpRules(MapDocument *doc, BmpRulesView &v, bool apply)
{
    const BmpSettings *settings = doc->map()->bmpSettings();
    v.aliases = settings->aliases();
    v.rules = settings->rules();
    v.blends = settings->blends();
    v.source = QStringLiteral("map");
    if (v.rules.isEmpty()) {
        const QString path = configFile(QStringLiteral("Rules.txt"));
        BmpRulesFile file;
        if (!file.read(path))
            throw Error(InternalError, QStringLiteral("Error reading %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()));
        v.ownAliases.list = file.aliasesCopy();
        v.ownRules.list = file.rulesCopy();
        v.aliases = v.ownAliases.list;
        v.rules = v.ownRules.list;
        v.rulesLoaded = true;
        v.source = QDir::toNativeSeparators(path);
        if (apply)
            doc->undoStack()->push(new SetBmpRules(doc, path, file.aliasesCopy(), file.rulesCopy()));
    }
    if (v.blends.isEmpty()) {
        const QStringList candidates = configCandidates(QStringLiteral("Blends.txt"));
        if (!candidates.isEmpty()) {
            BmpBlendsFile file;
            if (!file.read(candidates.first(), v.aliases))
                throw Error(InternalError, QStringLiteral("Error reading %1: %2").arg(QDir::toNativeSeparators(candidates.first()), file.errorString()));
            v.ownBlends.list = file.blendsCopy();
            v.blends = v.ownBlends.list;
            v.blendsLoaded = true;
            if (apply)
                doc->undoStack()->push(new SetBmpBlends(doc, candidates.first(), file.blendsCopy()));
        }
    }
}

bool parseColor(const QJsonValue &v, QRgb &out)
{
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() != 3)
            return false;
        out = qRgb(a.at(0).toInt(), a.at(1).toInt(), a.at(2).toInt());
        return true;
    }
    const QString s = v.toString().trimmed();
    if (s.startsWith(QLatin1Char('#'))) {
        const QColor c(s);
        if (!c.isValid())
            return false;
        out = c.rgb() | 0xff000000u;
        return true;
    }
    const QStringList parts = s.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() == 3) {
        bool a, b, c;
        const int r = parts.at(0).toInt(&a), g = parts.at(1).toInt(&b), bl = parts.at(2).toInt(&c);
        if (a && b && c) {
            out = qRgb(r, g, bl);
            return true;
        }
    }
    return false;
}

struct Terrain
{
    int bmp = 0;
    QRgb color = qRgb(0, 0, 0);
    QString label;
};

Terrain resolveTerrain(const BmpRulesView &v, const QJsonValue &type, const QJsonValue &color, int bmpParam)
{
    Terrain t;
    if (!color.isUndefined() && !color.isNull()) {
        if (!parseColor(color, t.color))
            throw Error(InvalidParams, QStringLiteral("Bad color; use \"#RRGGBB\", \"r g b\" or [r, g, b]"));
        t.bmp = bmpParam >= 0 ? bmpParam : 0;
        if (bmpParam < 0) {
            for (BmpRule *rule : v.rules) {
                if (rule->color == t.color) { t.bmp = rule->bitmapIndex; t.label = rule->label; break; }
            }
        }
        if (t.label.isEmpty()) {
            for (BmpRule *rule : v.rules)
                if (rule->color == t.color && rule->bitmapIndex == t.bmp) { t.label = rule->label; break; }
        }
        return t;
    }
    const QString name = type.toString().trimmed();
    if (name.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Give type or color"));
    const QString n = normalized(name);
    if (n == QLatin1String("none") || n == QLatin1String("erase") || n == QLatin1String("black")) {
        t.bmp = bmpParam >= 0 ? bmpParam : 0;
        t.label = QStringLiteral("none");
        return t;
    }
    auto accept = [&](BmpRule *rule) {
        if (bmpParam >= 0 && rule->bitmapIndex != bmpParam)
            return false;
        t.bmp = rule->bitmapIndex;
        t.color = rule->color;
        t.label = rule->label;
        return true;
    };
    for (int pass = 0; pass < 4; ++pass) {
        for (BmpRule *rule : v.rules) {
            if (pass < 3 && rule->obsolete)
                continue;
            bool match = false;
            if (pass == 0) match = rule->label.trimmed().compare(name, Qt::CaseInsensitive) == 0;
            else if (pass == 1) match = normalized(rule->label) == n;
            else if (pass == 2) match = rule->tileChoices.contains(name) || v.ruleTiles(rule).contains(name);
            else match = normalized(rule->label).contains(n);
            if (match && accept(rule))
                return t;
        }
    }
    QStringList labels;
    for (BmpRule *rule : v.rules)
        if (!rule->obsolete && (bmpParam < 0 || rule->bitmapIndex == bmpParam) && !labels.contains(rule->label.trimmed()))
            labels << rule->label.trimmed();
    throw Error(NotFound, QStringLiteral("Unknown terrain type '%1'. Known: %2").arg(name, labels.join(QStringLiteral(", "))));
}

QRegion bmpPixelsDifferent(Map *map, int bmpIndex, const QRegion &tileRgn, QRgb pixel)
{
    const QImage &img = map->rbmp(bmpIndex).rimage();
    const QRect bounds(QPoint(), map->size());
    QRegion out;
    for (QRect r : tileRgn) {
        r &= bounds;
        for (int y = r.top(); y <= r.bottom(); ++y) {
            int run = -1;
            for (int x = r.left(); x <= r.right(); ++x) {
                if (img.pixel(x, y) != pixel) {
                    if (run == -1) run = x;
                } else if (run != -1) {
                    out += QRect(run, y, x - run, 1);
                    run = -1;
                }
            }
            if (run != -1)
                out += QRect(run, y, r.right() - run + 1, 1);
        }
    }
    return out;
}

int paintBmp(MapDocument *doc, int bmpIndex, const QRegion &region, QRgb color, bool apply)
{
    const QRegion paintRgn = bmpPixelsDifferent(doc->map(), bmpIndex, region, color);
    if (paintRgn.isEmpty())
        return 0;
    if (apply) {
        const QRect r = paintRgn.boundingRect();
        QImage image(r.size(), QImage::Format_ARGB32);
        image.fill(Qt::black);
        QPainter painter(&image);
        for (const QRect &rc : paintRgn)
            painter.fillRect(rc.translated(-r.topLeft()), QColor(color));
        painter.end();
        doc->undoStack()->push(new PaintBMP(doc, bmpIndex, r.x(), r.y(), image, paintRgn));
    }
    return regionArea(paintRgn);
}

QString colorName(QRgb c)
{
    return QColor(c).name();
}

} // namespace

namespace {


class CurbEngine
{
public:
    enum Corner { CornerNW, CornerNE, CornerSE, CornerSW };
    enum Edge { EdgeE, EdgeS };

    CurbEngine(MapDocument *doc, Canvas *cv, const QString &layer, const QVector<Tile*> &tiles, bool suppress)
        : mDoc(doc), mCv(cv), mLayer(cv->key(layer)), mTiles(tiles), mSuppress(suppress)
    {
        BmpBlender *blender = doc->mapComposite()->bmpBlender();
        mBlendTiles = blender->knownBlendTiles();
        mBlendLayers = blender->blendLayers();
    }

    QMap<QString, QRegion> noBlendRgn;

    static void toCorner(const QPointF &tilePosF, Corner &corner)
    {
        const QPoint tilePos(qFloor(tilePosF.x()), qFloor(tilePosF.y()));
        const qreal dW = tilePosF.x() - tilePos.x(), dN = tilePosF.y() - tilePos.y();
        if (dW < 0.5 && dN < 0.5) corner = CornerNW;
        else if (dW >= 0.5 && dN >= 0.5) corner = CornerSE;
        else if (dW < 0.5) corner = CornerSW;
        else corner = CornerNE;
    }

    void drawLine(const QPointF &a, const QPointF &b, bool farSide)
    {
        QPointF s, e;
        if (a.y() == b.y()) {
            const qreal yF = a.y() - 1 + 0.75;
            const bool east = b.x() > a.x();
            s = QPointF(east ? a.x() + 0.25 : a.x() - 0.25, yF);
            e = QPointF(east ? b.x() - 0.25 : b.x() + 0.25, yF);
            if (s.x() == e.x())
                e.setX(e.x() + (east ? 0.001 : -0.001));
        } else {
            const qreal xF = a.x() - 1 + 0.75;
            const bool south = b.y() > a.y();
            s = QPointF(xF, south ? a.y() + 0.25 : a.y() - 0.25);
            e = QPointF(xF, south ? b.y() - 0.25 : b.y() + 0.25);
            if (s.y() == e.y())
                e.setY(e.y() + (south ? 0.001 : -0.001));
        }
        Corner cs, ce;
        toCorner(s, cs);
        toCorner(e, ce);
        drawEdge(s, cs, e, ce, farSide);
    }

    void drawEdge(const QPointF &start, Corner cornerStart, const QPointF &end, Corner cornerEnd, bool farSide)
    {
        QHash<quint64, Tile*> stamp;
        QMap<QString, QRegion> eraseRgn;
        getMapChanges(start, cornerStart, end, cornerEnd, farSide, stamp, eraseRgn);
        commit(stamp, eraseRgn);
    }

    void raiseLower(const QPointF &start, const QPointF &end)
    {
        QHash<quint64, Tile*> stamp;
        QMap<QString, QRegion> eraseRgn;
        raiseLowerChanges(start, end, stamp, eraseRgn);
        commit(stamp, eraseRgn);
    }

    bool isHorizontalCurb(Tile *t) const
    {
        return t && t != reinterpret_cast<Tile*>(quintptr(-1))
                && (t == mTiles[Curb::FarS] || t == mTiles[Curb::NearS]);
    }
    bool isVerticalCurb(Tile *t) const
    {
        return t && t != reinterpret_cast<Tile*>(quintptr(-1))
                && (t == mTiles[Curb::FarE] || t == mTiles[Curb::NearE]);
    }

private:
    Tile *cur(int x, int y) const { return mCv->contains(x, y) ? mCv->at(mLayer, x, y) : nullptr; }

    static Tile *stampAt(const QHash<quint64, Tile*> &stamp, int x, int y)
    {
        return stamp.value(cellKey(x, y), nullptr);
    }

    void commit(const QHash<quint64, Tile*> &stamp, const QMap<QString, QRegion> &eraseRgn)
    {
        for (auto it = stamp.constBegin(); it != stamp.constEnd(); ++it) {
            if (!it.value())
                continue;
            const QPoint c = keyCell(it.key());
            mCv->set(mLayer, c.x(), c.y(), it.value());
        }
        for (auto it = eraseRgn.constBegin(); it != eraseRgn.constEnd(); ++it)
            for (const QRect &r : it.value())
                for (int y = r.top(); y <= r.bottom(); ++y)
                    for (int x = r.left(); x <= r.right(); ++x)
                        mCv->set(it.key(), x, y, nullptr);
    }

    void getMapChanges(const QPointF &start, Corner cornerStart, const QPointF &end, Corner cornerEnd, bool farSide,
                       QHash<quint64, Tile*> &stamp, QMap<QString, QRegion> &eraseRgn)
    {
        const int sx = qFloor(start.x()), sy = qFloor(start.y());
        const int ex = qFloor(end.x()), ey = qFloor(end.y());
        if (qAbs(start.x() - end.x()) > qAbs(start.y() - end.y())) {
            if (start.x() > end.x()) {
                for (int x = sx; x >= ex; x--) {
                    const bool half = ((sx == ex) && (cornerStart == cornerEnd))
                            || ((sx != ex && x == sx) && (cornerStart == CornerSW || cornerStart == CornerNW))
                            || ((sx != ex && x == ex) && (cornerEnd == CornerNE || cornerEnd == CornerSE));
                    drawEdgeTile(x, sy, EdgeS, half, farSide, stamp, eraseRgn);
                }
                return;
            }
            for (int x = sx; x <= ex; x++) {
                const bool half = ((sx == ex) && (cornerStart == cornerEnd))
                        || ((sx != ex && x == sx) && (cornerStart == CornerNE || cornerStart == CornerSE))
                        || ((sx != ex && x == ex) && (cornerEnd == CornerSW || cornerEnd == CornerNW));
                drawEdgeTile(x, sy, EdgeS, half, farSide, stamp, eraseRgn);
            }
        } else {
            if (start.y() > end.y()) {
                for (int y = sy; y >= ey; y--) {
                    const bool half = ((sy == ey) && (cornerStart == cornerEnd))
                            || ((sy != ey && y == sy) && (cornerStart == CornerNW || cornerStart == CornerNE))
                            || ((sy != ey && y == ey) && (cornerEnd == CornerSW || cornerEnd == CornerSE));
                    drawEdgeTile(sx, y, EdgeE, half, farSide, stamp, eraseRgn);
                }
                return;
            }
            for (int y = sy; y <= ey; y++) {
                const bool half = ((sy == ey) && (cornerStart == cornerEnd))
                        || ((sy != ey && y == sy) && (cornerStart == CornerSW || cornerStart == CornerSE))
                        || ((sy != ey && y == ey) && (cornerEnd == CornerNW || cornerEnd == CornerNE));
                drawEdgeTile(sx, y, EdgeE, half, farSide, stamp, eraseRgn);
            }
        }
    }

    void drawEdgeTile(int x, int y, Edge edge, bool half, bool farSide,
                      QHash<quint64, Tile*> &stamp, QMap<QString, QRegion> &eraseRgn)
    {
        Q_UNUSED(eraseRgn)
        if (!mCv->contains(x, y))
            return;
        const QVector<Tile*> &tiles = mTiles;
        Tile *tile = nullptr;
        Tile *CURRENT = cur(x, y);
        Tile *currentW = cur(x - 1, y);
        Tile *currentE = cur(x + 1, y);
        Tile *currentN = cur(x, y - 1);
        Tile *currentS = cur(x, y + 1);
        if (Tile *t = stampAt(stamp, x - 1, y)) currentW = t;
        if (Tile *t = stampAt(stamp, x + 1, y)) currentE = t;
        if (Tile *t = stampAt(stamp, x, y - 1)) currentN = t;
        if (Tile *t = stampAt(stamp, x, y + 1)) currentS = t;

        Tile *farE = tiles[Curb::FarE];
        Tile *farS = tiles[Curb::FarS];
        Tile *farSE = tiles[Curb::FarSE];
        Tile *farJoinSE = tiles[Curb::FarJoinSE];
        Tile *farEJoinS = tiles[Curb::FarEJoinS];
        Tile *farSJoinE = tiles[Curb::FarSJoinE];
        Tile *nearE = tiles[Curb::NearE];
        Tile *nearS = tiles[Curb::NearS];
        Tile *nearSE = tiles[Curb::NearSE];
        Tile *nearJoinSE = tiles[Curb::NearJoinSE];
        Tile *nearEJoinS = tiles[Curb::NearEJoinS];
        Tile *nearSJoinE = tiles[Curb::NearSJoinE];

        if (edge == EdgeE) {
            if (!half && (currentE == nearS || currentE == nearSJoinE || currentE == nearSE))
                tile = farEJoinS;
            else if (!half && (currentW == farJoinSE || currentW == farS))
                tile = farSE;
            else if (half && (currentE == farS || currentE == farSE))
                tile = farJoinSE;
            else if (half && (currentW == farS || currentW == farJoinSE || CURRENT == farS))
                tile = farSJoinE;
            else if (!half && (currentS == farE || currentS == farSE || currentS == farEJoinS
                               || currentN == farJoinSE || currentN == farE || currentN == nearSJoinE))
                tile = farE;
            else if (!half && (CURRENT == farS))
                tile = farSE;
            else if (!half && (currentE == farS || currentE == farSJoinE))
                tile = nearEJoinS;
            else if (half && (currentS == nearE || currentS == nearSE || currentE == nearS || currentE == nearSE))
                tile = nearJoinSE;
            else if (half && (CURRENT == nearS))
                tile = nearSJoinE;
            else if (!half && (currentW == nearS || currentW == nearJoinSE))
                tile = nearSE;
            else if (!half && (currentS == nearE || currentS == nearSE))
                tile = nearE;
            else if (!half && (CURRENT == nearS))
                tile = nearSE;
            else if (!half)
                tile = farSide ? farE : nearE;
        } else if (edge == EdgeS) {
            if (!half && (currentS == nearEJoinS || currentS == nearSE || currentS == nearE || currentS == nearSE))
                tile = farSJoinE;
            else if (half && (currentN == farE || currentN == farJoinSE || currentN == nearSJoinE || CURRENT == farE))
                tile = farEJoinS;
            else if (half && (currentS == farE || currentS == farSE || currentS == farEJoinS
                              || currentE == farS || currentE == farSE || currentE == farSJoinE))
                tile = farJoinSE;
            else if (!half && (currentN == farJoinSE || currentN == farE))
                tile = farSE;
            else if (!half && (currentW == farS || currentW == farJoinSE || currentW == nearEJoinS
                               || currentE == farS || currentE == farSJoinE || currentE == farSE))
                tile = farS;
            else if (!half && (currentS == farE || currentS == farSE || currentS == farEJoinS))
                tile = nearSJoinE;
            else if (half && (currentS == nearE || currentS == nearSE || currentS == nearEJoinS
                              || currentE == nearS || currentE == nearSE || currentE == nearSJoinE))
                tile = nearJoinSE;
            else if (!half && (currentN == nearE || currentN == farSJoinE || currentN == nearJoinSE))
                tile = nearSE;
            else if (half && (CURRENT == nearE))
                tile = nearEJoinS;
            else if (!half && (CURRENT == nearE || CURRENT == nearEJoinS))
                tile = nearSE;
            else if (!half)
                tile = farSide ? farS : nearS;
        }

        if (tile == reinterpret_cast<Tile*>(quintptr(-1)))
            return;

        stamp.insert(cellKey(x, y), tile);

        if (!mSuppress || !tile)
            return;

        const bool isFar = tiles.indexOf(tile) < Curb::FirstNear;
        if (!isFar) {
            if (tile == nearJoinSE) return;
            if (edge == EdgeE) x += 1;
            else y += 1;
        }
        if (!mCv->contains(x, y))
            return;
        for (const QString &layerName : mBlendLayers) {
            if (mBlendTiles.contains(mCv->at(layerName, x, y)))
                mCv->set(layerName, x, y, nullptr);
            MapNoBlend *noBlend = mDoc->map()->noBlend(layerName);
            if (!noBlend->get(x, y))
                noBlendRgn[layerName] += QRect(x, y, 1, 1);
        }
    }

    void raiseLowerChanges(const QPointF &start, const QPointF &end,
                           QHash<quint64, Tile*> &stamp, QMap<QString, QRegion> &eraseRgn)
    {
        int sx = qFloor(start.x()), sy = qFloor(start.y());
        int ex = qFloor(end.x()), ey = qFloor(end.y());
        if (sx > ex) qSwap(sx, ex);
        if (sy > ey) qSwap(sy, ey);
        if (qAbs(start.x() - end.x()) > qAbs(start.y() - end.y())) {
            for (int x = sx; x <= ex; x++)
                raiseLowerTile(sx, sy, ex, ey, x, sy, stamp, eraseRgn);
        } else {
            for (int y = sy; y <= ey; y++)
                raiseLowerTile(sx, sy, ex, ey, sx, y, stamp, eraseRgn);
        }
    }

    void raiseLowerTile(int sx, int sy, int ex, int ey, int x, int y,
                        QHash<quint64, Tile*> &stamp, QMap<QString, QRegion> &eraseRgn)
    {
        if (!mCv->contains(x, y))
            return;
        const QVector<Tile*> &tiles = mTiles;
        Tile *tile = nullptr;
        Tile *CURRENT = cur(x, y);
        Tile *currentE = cur(x + 1, y);
        Tile *currentS = cur(x, y + 1);
        Tile *farE = tiles[Curb::FarE];
        Tile *farS = tiles[Curb::FarS];
        Tile *nearE = tiles[Curb::NearE];
        Tile *nearS = tiles[Curb::NearS];

        bool lower = true;
        int dx = 0, dy = 0;
        if (x == sx && CURRENT == farS) {
            tile = tiles[Curb::FarSunkenJoinW];
            dy = 1;
        } else if (x == ex && CURRENT == farS) {
            tile = tiles[Curb::FarSunkenJoinE];
            dy = 1;
        } else if (x > sx && x < ex && CURRENT == farS) {
            tile = tiles[Curb::FarSunkenN];
            dy = 1;
        } else if (currentS == tiles[Curb::FarSunkenJoinW]
                   || currentS == tiles[Curb::FarSunkenJoinE]
                   || currentS == tiles[Curb::FarSunkenN]) {
            tile = farS;
            dy = 1;
            lower = false;
        } else if (x == sx && CURRENT == nearS) {
            tile = tiles[Curb::NearSunkenJoinW];
        } else if (x == ex && CURRENT == nearS) {
            tile = tiles[Curb::NearSunkenJoinE];
        } else if (x > sx && x < ex && CURRENT == nearS) {
            tile = tiles[Curb::NearSunkenS];
        } else if (CURRENT == tiles[Curb::NearSunkenJoinW]
                   || CURRENT == tiles[Curb::NearSunkenJoinE]
                   || CURRENT == tiles[Curb::NearSunkenS]) {
            tile = nearS;
            lower = false;
        }

        if (y == sy && CURRENT == farE) {
            tile = tiles[Curb::FarSunkenJoinN];
            dx = 1;
        } else if (y == ey && CURRENT == farE) {
            tile = tiles[Curb::FarSunkenJoinS];
            dx = 1;
        } else if (y > sy && y < ey && CURRENT == farE) {
            tile = tiles[Curb::FarSunkenW];
            dx = 1;
        } else if (currentE == tiles[Curb::FarSunkenJoinN]
                   || currentE == tiles[Curb::FarSunkenJoinS]
                   || currentE == tiles[Curb::FarSunkenW]) {
            tile = farE;
            dx = 1;
            lower = false;
        } else if (y == sy && CURRENT == nearE) {
            tile = tiles[Curb::NearSunkenJoinN];
        } else if (y == ey && CURRENT == nearE) {
            tile = tiles[Curb::NearSunkenJoinS];
        } else if (y > sy && y < ey && CURRENT == nearE) {
            tile = tiles[Curb::NearSunkenE];
        } else if (CURRENT == tiles[Curb::NearSunkenJoinN]
                   || CURRENT == tiles[Curb::NearSunkenJoinS]
                   || CURRENT == tiles[Curb::NearSunkenE]) {
            tile = nearE;
            lower = false;
        }

        if (tile == nullptr || tile == reinterpret_cast<Tile*>(quintptr(-1)))
            return;

        if (dx == 1) {
            x += lower ? 0 : 1;
            eraseRgn[mLayer] += QRect(x, y, 1, 1);
            x += lower ? 1 : -1;
        }
        if (dy == 1) {
            y += lower ? 0 : 1;
            eraseRgn[mLayer] += QRect(x, y, 1, 1);
            y += lower ? 1 : -1;
        }
        stamp.insert(cellKey(x, y), tile);
    }

    MapDocument *mDoc;
    Canvas *mCv;
    QString mLayer;
    QVector<Tile*> mTiles;
    bool mSuppress;
    QSet<Tile*> mBlendTiles;
    QStringList mBlendLayers;
};


class EdgeEngine
{
public:
    enum Edge { EdgeW, EdgeN, EdgeE, EdgeS };

    EdgeEngine(MapDocument *doc, Canvas *cv, const QString &layer, const QVector<Tile*> &tiles,
               bool suppress, int dashLen, int dashGap)
        : mDoc(doc), mCv(cv), mLayer(cv->key(layer)), mTiles(tiles), mSuppress(suppress)
        , mDashLen(dashLen), mDashGap(dashGap)
    {
        BmpBlender *blender = doc->mapComposite()->bmpBlender();
        mBlendTiles = blender->knownBlendTiles();
        mBlendLayers = blender->blendLayers();
    }

    QMap<QString, QRegion> noBlendRgn;

    void drawEdge(int sx, int sy, int ex, int ey, Edge edge)
    {
        QHash<quint64, Tile*> stamp;
        QRegion gaps;
        getMapChanges(sx, sy, ex, ey, edge, stamp, gaps);
        for (auto it = stamp.constBegin(); it != stamp.constEnd(); ++it) {
            const QPoint c = keyCell(it.key());
            mCv->set(mLayer, c.x(), c.y(), it.value());
        }
        for (const QRect &r : gaps)
            for (int y = r.top(); y <= r.bottom(); ++y)
                for (int x = r.left(); x <= r.right(); ++x)
                    mCv->set(mLayer, x, y, nullptr);
    }

private:
    void getMapChanges(int sx, int sy, int ex, int ey, Edge edge,
                       QHash<quint64, Tile*> &stamp, QRegion &gaps)
    {
        if (mDashLen > 0 && mDashGap > 0) {
            if (edge == EdgeN || edge == EdgeS) {
                if (sx > ex) {
                    for (int x = sx; x >= ex; ) {
                        for (int n = 0; n < mDashLen && x >= ex; n++, x--)
                            drawEdgeTile(x, sy, edge, stamp, gaps);
                        for (int n = 0; n < mDashGap && x >= ex; n++, x--)
                            gaps += QRect(x, sy, 1, 1);
                    }
                    return;
                }
                for (int x = sx; x <= ex; ) {
                    for (int n = 0; n < mDashLen && x <= ex; n++, x++)
                        drawEdgeTile(x, sy, edge, stamp, gaps);
                    for (int n = 0; n < mDashGap && x <= ex; n++, x++)
                        gaps += QRect(x, sy, 1, 1);
                }
            } else {
                if (sy > ey) {
                    for (int y = sy; y >= ey; ) {
                        for (int n = 0; n < mDashLen && y >= ey; n++, y--)
                            drawEdgeTile(sx, y, edge, stamp, gaps);
                        for (int n = 0; n < mDashGap && y >= ey; n++, y--)
                            gaps += QRect(sx, y, 1, 1);
                    }
                    return;
                }
                for (int y = sy; y <= ey; ) {
                    for (int n = 0; n < mDashLen && y <= ey; n++, y++)
                        drawEdgeTile(sx, y, edge, stamp, gaps);
                    for (int n = 0; n < mDashGap && y <= ey; n++, y++)
                        gaps += QRect(sx, y, 1, 1);
                }
            }
            return;
        }
        if (edge == EdgeN || edge == EdgeS) {
            if (sx > ex) qSwap(sx, ex);
            for (int x = sx; x <= ex; x++)
                drawEdgeTile(x, sy, edge, stamp, gaps);
        } else {
            if (sy > ey) qSwap(sy, ey);
            for (int y = sy; y <= ey; y++)
                drawEdgeTile(sx, y, edge, stamp, gaps);
        }
    }

    void drawEdgeTile(int x, int y, Edge edge, QHash<quint64, Tile*> &stamp, QRegion &gaps)
    {
        if (!mCv->contains(x, y))
            return;
        const QVector<Tile*> &tiles = mTiles;
        Tile *tile = nullptr;
        Tile *currentW = mCv->at(mLayer, x - 1, y);
        Tile *currentE = mCv->at(mLayer, x + 1, y);
        Tile *currentN = mCv->at(mLayer, x, y - 1);
        Tile *currentS = mCv->at(mLayer, x, y + 1);

        Tile *w = tiles[Edges::EdgeW];
        Tile *n = tiles[Edges::EdgeN];
        Tile *e = tiles[Edges::EdgeE];
        Tile *s = tiles[Edges::EdgeS];
        Tile *nwOuter = tiles[Edges::OuterNW];
        Tile *neOuter = tiles[Edges::OuterNE];
        Tile *seOuter = tiles[Edges::OuterSE];
        Tile *swOuter = tiles[Edges::OuterSW];
        Tile *nwInner = tiles[Edges::InnerNW];
        Tile *neInner = tiles[Edges::InnerNE];
        Tile *seInner = tiles[Edges::InnerSE];
        Tile *swInner = tiles[Edges::InnerSW];

        if (edge == EdgeW) {
            tile = w;
            if (currentW == n || currentW == nwOuter || currentW == swInner)
                tile = seInner;
            else if (currentW == s || currentW == swOuter || currentW == nwInner)
                tile = neInner;
            else if (currentE == n || currentE == neOuter || currentE == seInner)
                tile = nwOuter;
            else if (currentE == s || currentE == seOuter || currentE == neInner)
                tile = swOuter;
        } else if (edge == EdgeN) {
            tile = n;
            if (currentN == e || currentN == neOuter || currentN == nwInner)
                tile = swInner;
            else if (currentN == w || currentN == nwOuter || currentN == neInner)
                tile = seInner;
            else if (currentS == w || currentS == swOuter || currentS == seInner)
                tile = nwOuter;
            else if (currentS == e || currentS == seOuter || currentS == swInner)
                tile = neOuter;
        } else if (edge == EdgeE) {
            tile = e;
            if (currentE == n || currentE == neOuter || currentE == seInner)
                tile = swInner;
            else if (currentE == s || currentE == seOuter || currentE == neInner)
                tile = nwInner;
            else if (currentW == n || currentW == nwOuter || currentW == swInner)
                tile = neOuter;
            else if (currentW == s || currentW == swOuter || currentW == nwInner)
                tile = seOuter;
        } else if (edge == EdgeS) {
            tile = s;
            if (currentS == e || currentS == seOuter || currentS == swInner)
                tile = nwInner;
            else if (currentS == w || currentS == swOuter || currentS == seInner)
                tile = neInner;
            else if (currentN == w || currentN == nwOuter || currentN == neInner)
                tile = swOuter;
            else if (currentN == e || currentN == neOuter || currentN == nwInner)
                tile = seOuter;
        }

        if (tile == reinterpret_cast<Tile*>(quintptr(-1))) {
            gaps += QRect(x, y, 1, 1);
            return;
        }

        stamp.insert(cellKey(x, y), tile);

        if (!mSuppress)
            return;
        for (const QString &layerName : mBlendLayers) {
            if (mBlendTiles.contains(mCv->at(layerName, x, y)))
                mCv->set(layerName, x, y, nullptr);
            MapNoBlend *noBlend = mDoc->map()->noBlend(layerName);
            if (!noBlend->get(x, y))
                noBlendRgn[layerName] += QRect(x, y, 1, 1);
        }
    }

    MapDocument *mDoc;
    Canvas *mCv;
    QString mLayer;
    QVector<Tile*> mTiles;
    bool mSuppress;
    int mDashLen;
    int mDashGap;
    QSet<Tile*> mBlendTiles;
    QStringList mBlendLayers;
};


class FenceEngine
{
public:
    FenceEngine(Canvas *cv, const QString &layer, const QVector<Tile*> &tiles)
        : mCv(cv), mLayer(cv->key(layer)), mTiles(tiles)
    {}

    void drawWestEdge(int sx, int sy, int ey)
    {
        Tile *t[2] = { mTiles[Fence::West1], mTiles[Fence::West2] };
        QHash<quint64, Tile*> stamp;
        if (sy > ey) {
            int n = 1;
            for (int y = sy; y >= ey; y--) {
                if (!mCv->contains(sx, y))
                    continue;
                Tile *CURRENT = mCv->at(mLayer, sx, y);
                if (CURRENT == mTiles[Fence::North1])
                    stamp.insert(cellKey(sx, y), mTiles[Fence::NorthWest]);
                else if (CURRENT != mTiles[Fence::NorthWest])
                    stamp.insert(cellKey(sx, y), t[n]);
                n = !n;
            }
        } else {
            int n = 0;
            for (int y = sy; y <= ey; y++) {
                if (!mCv->contains(sx, y))
                    continue;
                Tile *CURRENT = mCv->at(mLayer, sx, y);
                if (CURRENT == mTiles[Fence::North1])
                    stamp.insert(cellKey(sx, y), mTiles[Fence::NorthWest]);
                else if (CURRENT != mTiles[Fence::NorthWest])
                    stamp.insert(cellKey(sx, y), t[n]);
                n = !n;
            }
        }
        commit(stamp);
    }

    void drawNorthEdge(int sx, int sy, int ex)
    {
        Tile *t[2] = { mTiles[Fence::North1], mTiles[Fence::North2] };
        QHash<quint64, Tile*> stamp;
        if (sx > ex) {
            int n = 1;
            for (int x = sx; x >= ex; x--) {
                if (!mCv->contains(x, sy))
                    continue;
                Tile *CURRENT = mCv->at(mLayer, x, sy);
                if (CURRENT == mTiles[Fence::West1])
                    stamp.insert(cellKey(x, sy), mTiles[Fence::NorthWest]);
                else if (CURRENT != mTiles[Fence::NorthWest])
                    stamp.insert(cellKey(x, sy), t[n]);
                n = !n;
            }
        } else {
            int n = 0;
            for (int x = sx; x <= ex; x++) {
                if (!mCv->contains(x, sy))
                    continue;
                Tile *CURRENT = mCv->at(mLayer, x, sy);
                if (CURRENT == mTiles[Fence::West1])
                    stamp.insert(cellKey(x, sy), mTiles[Fence::NorthWest]);
                else if (CURRENT != mTiles[Fence::NorthWest])
                    stamp.insert(cellKey(x, sy), t[n]);
                n = !n;
            }
        }
        commit(stamp);
    }

    Tile *gateTile(int x, int y, bool west) const
    {
        if (!mCv->contains(x, y))
            return nullptr;
        Tile *CURRENT = mCv->at(mLayer, x, y);
        if (CURRENT && (CURRENT == mTiles[Fence::West1] || CURRENT == mTiles[Fence::West2]))
            return mTiles[Fence::GateSpaceW];
        if (CURRENT && (CURRENT == mTiles[Fence::North1] || CURRENT == mTiles[Fence::North2]))
            return mTiles[Fence::GateSpaceN];
        return mTiles[west ? Fence::GateDoorW : Fence::GateDoorN];
    }

    bool isWestPiece(Tile *t) const
    {
        return t && (t == mTiles[Fence::West1] || t == mTiles[Fence::West2]);
    }

private:
    void commit(const QHash<quint64, Tile*> &stamp)
    {
        for (auto it = stamp.constBegin(); it != stamp.constEnd(); ++it) {
            if (!it.value())
                continue;
            const QPoint c = keyCell(it.key());
            mCv->set(mLayer, c.x(), c.y(), it.value());
        }
    }

    Canvas *mCv;
    QString mLayer;
    QVector<Tile*> mTiles;
};

QVector<Tile*> resolveStyleTiles(TileResolver &res, const QVector<QString> &names, Tile *missing)
{
    QVector<Tile*> tiles(names.size(), missing);
    for (int i = 0; i < names.size(); ++i)
        tiles[i] = res.resolve(names.at(i), missing);
    return tiles;
}

void checkAxisPath(const QVector<QPoint> &path, const char *what)
{
    for (int i = 0; i + 1 < path.size(); ++i) {
        const QPoint a = path.at(i), b = path.at(i + 1);
        if (a == b)
            throw Error(InvalidParams, QStringLiteral("%1: points %2 and %3 are the same").arg(L(what)).arg(i).arg(i + 1));
        if (a.x() != b.x() && a.y() != b.y())
            throw Error(InvalidParams, QStringLiteral("%1: segment %2 is not horizontal or vertical").arg(L(what)).arg(i));
    }
}

QString defaultLayer(Map *map, const QString &styleLayer, const QString &param, const QStringList &fallbacks)
{
    if (!param.isEmpty())
        return param;
    if (!styleLayer.isEmpty())
        return styleLayer;
    for (const QString &f : fallbacks)
        if (findTileLayer(map, f))
            return f;
    return fallbacks.last();
}


struct BoundaryEdge
{
    QPoint a, b;
};

QVector<QVector<QPoint>> boundaryChains(const QSet<quint64> &cells, const QSet<QPair<quint64, int>> &open)
{
    QMultiHash<quint64, int> outgoing;
    QVector<BoundaryEdge> edges;
    QVector<int> dirs;
    auto addEdge = [&](QPoint a, QPoint b, int dir) {
        if (open.contains(qMakePair(cellKey(a.x(), a.y()), dir)))
            return;
        edges.append({a, b});
        dirs.append(dir);
        outgoing.insert(cellKey(a.x(), a.y()), edges.size() - 1);
    };
    for (quint64 k : cells) {
        const QPoint c = keyCell(k);
        const int x = c.x(), y = c.y();
        if (!cells.contains(cellKey(x, y - 1))) addEdge(QPoint(x, y), QPoint(x + 1, y), 0);
        if (!cells.contains(cellKey(x + 1, y))) addEdge(QPoint(x + 1, y), QPoint(x + 1, y + 1), 1);
        if (!cells.contains(cellKey(x, y + 1))) addEdge(QPoint(x + 1, y + 1), QPoint(x, y + 1), 2);
        if (!cells.contains(cellKey(x - 1, y))) addEdge(QPoint(x, y + 1), QPoint(x, y), 3);
    }
    QSet<quint64> hasIncoming;
    for (const BoundaryEdge &e : edges)
        hasIncoming.insert(cellKey(e.b.x(), e.b.y()));
    QVector<bool> used(edges.size(), false);
    QVector<QVector<QPoint>> chains;
    auto follow = [&](int first) {
        QVector<QPoint> chain;
        chain << edges.at(first).a;
        int cur = first;
        int lastDir = -1;
        while (cur >= 0 && !used.at(cur)) {
            used[cur] = true;
            const BoundaryEdge &e = edges.at(cur);
            if (dirs.at(cur) == lastDir)
                chain.last() = e.b;
            else
                chain << e.b;
            lastDir = dirs.at(cur);
            int next = -1;
            const QList<int> outs = outgoing.values(cellKey(e.b.x(), e.b.y()));
            for (int candidate : outs) {
                if (used.at(candidate))
                    continue;
                if (next < 0 || dirs.at(candidate) == (lastDir + 1) % 4)
                    next = candidate;
            }
            cur = next;
        }
        if (chain.size() >= 2)
            chains << chain;
    };
    for (int i = 0; i < edges.size(); ++i)
        if (!used.at(i) && !hasIncoming.contains(cellKey(edges.at(i).a.x(), edges.at(i).a.y())))
            follow(i);
    for (int i = 0; i < edges.size(); ++i)
        if (!used.at(i))
            follow(i);
    return chains;
}

int drawCurbChains(CurbEngine &curbs, const QVector<QVector<QPoint>> &chains, bool swapSides)
{
    int segments = 0;
    for (const QVector<QPoint> &chain : chains) {
        const bool closed = chain.size() > 2 && chain.first() == chain.last();
        for (int i = 0; i + 1 < chain.size(); ++i) {
            const QPoint a = chain.at(i), b = chain.at(i + 1);
            const bool farSide = (b.x() > a.x() || b.y() < a.y()) != swapSides;
            curbs.drawLine(a, b, farSide);
            ++segments;
        }
        if (closed) {
            const QPoint a = chain.at(0), b = chain.at(1);
            curbs.drawLine(a, b, (b.x() > a.x() || b.y() < a.y()) != swapSides);
        }
    }
    return segments;
}

} // namespace

namespace {

QJsonObject arrayOf(const char *itemType, const char *description)
{
    QJsonObject o = T("array", description);
    o.insert(L("items"), T(itemType));
    return o;
}

QJsonObject regionProps()
{
    return props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                  {"rect", T("object", "{x, y, w, h}")},
                  {"rects", arrayOf("object", "List of {x, y, w, h}")},
                  {"polygon", arrayOf("array", "Polygon vertices as tile cells [[x, y], ...]; outline and inside are included")},
                  {"cells", arrayOf("array", "Single cells [[x, y], ...]")},
                  {"region", T("object", "Any of the region forms above, nested")}});
}

QJsonObject merged(QJsonObject a, const QJsonObject &b)
{
    for (auto it = b.begin(); it != b.end(); ++it)
        a.insert(it.key(), it.value());
    return a;
}

QJsonObject terrainResult(const Terrain &t)
{
    QJsonObject o;
    o.insert(L("type"), t.label);
    o.insert(L("bmp"), t.bmp);
    o.insert(L("color"), colorName(t.color));
    return o;
}

void addRulesInfo(QJsonObject &r, const BmpRulesView &v)
{
    if (v.rulesLoaded)
        r.insert(L("rulesLoaded"), v.source);
    if (v.blendsLoaded)
        r.insert(L("blendsLoaded"), true);
}

QMap<QString, QRegion> legendRegions(MapDocument *doc, const QJsonObject &p)
{
    QMap<QString, QRegion> out;
    const QJsonArray rows = p.value(L("rows")).toArray();
    const QJsonObject legend = p.value(L("legend")).toObject();
    const int ox = intParam(p, "x", 0), oy = intParam(p, "y", 0);
    QMap<QString, QVector<QPoint>> cells;
    for (int r = 0; r < rows.size(); ++r) {
        const QString row = rows.at(r).toString();
        for (int c = 0; c < row.size(); ++c) {
            const QString key(row.at(c));
            if (key == QLatin1String(".") || key == QLatin1String(" "))
                continue;
            if (!legend.contains(key))
                throw Error(InvalidParams, QStringLiteral("rows[%1][%2]: '%3' is not in legend").arg(r).arg(c).arg(key));
            cells[key] << QPoint(ox + c, oy + r);
        }
    }
    for (auto it = cells.begin(); it != cells.end(); ++it) {
        const QRegion rgn = cellsRegion(it.value());
        checkRegion(doc, rgn);
        out.insert(it.key(), rgn);
    }
    return out;
}

QJsonValue paintTerrain(MapDocument *doc, const QJsonObject &p, Context &ctx, int forcedBmp)
{
    const int bmpParam = forcedBmp >= 0 ? forcedBmp : intParam(p, "bmp", -1);
    if (bmpParam > 1)
        throw Error(InvalidParams, QStringLiteral("bmp must be 0 or 1"));
    BmpRulesView rules;
    loadBmpRules(doc, rules, !ctx.dryRun);

    struct Job { Terrain t; QRegion rgn; };
    QVector<Job> jobs;
    if (p.contains(L("rows"))) {
        const QJsonObject legend = p.value(L("legend")).toObject();
        const QMap<QString, QRegion> regions = legendRegions(doc, p);
        for (auto it = regions.begin(); it != regions.end(); ++it) {
            const QJsonValue v = legend.value(it.key());
            QRgb dummy;
            const bool isColor = v.isArray() || (v.isString() && (v.toString().startsWith(QLatin1Char('#')) || parseColor(v, dummy)));
            jobs.append({resolveTerrain(rules, isColor ? QJsonValue() : v, isColor ? v : QJsonValue(), bmpParam), it.value()});
        }
    } else {
        jobs.append({resolveTerrain(rules, p.value(L("type")), p.value(L("color")), bmpParam), requireRegion(doc, p)});
    }
    if (jobs.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Nothing to paint"));

    const bool hasSeed = p.contains(L("seed"));
    const quint32 seed = quint32(intParam(p, "seed", 0));
    QJsonArray painted;
    int total = 0;
    QRegion all;
    for (const Job &job : jobs) {
        if (hasSeed && !ctx.dryRun)
            doc->undoStack()->push(new SetBmpRands(doc, job.t.bmp, job.rgn, seed));
        const int n = paintBmp(doc, job.t.bmp, job.rgn, job.t.color, !ctx.dryRun);
        QJsonObject o = terrainResult(job.t);
        o.insert(L("pixels"), n);
        o.insert(L("cells"), regionArea(job.rgn));
        painted.append(o);
        total += n;
        all += job.rgn;
    }
    bool applied = false;
    if (boolParam(p, "apply", false)) {
        if (!ctx.dryRun) {
            BmpBlender *blender = doc->mapComposite()->bmpBlender();
            blender->flush(all.boundingRect().adjusted(-3, -3, 3, 3));
            QRgb black = qRgb(0, 0, 0);
            QRegion rgn = bmpPixelsDifferent(doc->map(), 0, all, black) | bmpPixelsDifferent(doc->map(), 1, all, black);
            if (!rgn.isEmpty())
                doc->undoStack()->push(new BmpToLayers(doc, rgn, false));
        }
        applied = true;
    }
    QJsonObject r;
    if (ctx.dryRun)
        r.insert(L("dryRun"), true);
    r.insert(L("painted"), painted);
    r.insert(L("pixels"), total);
    r.insert(L("bounds"), rectJson(all.boundingRect()));
    r.insert(L("baked"), applied);
    addRulesInfo(r, rules);
    if (!ctx.dryRun)
        followEdit(doc, all.boundingRect().center().x(), all.boundingRect().center().y());
    return r;
}

struct RoadsLines
{
    QString name;
    QString innerNS, innerWE, outerNS, outerWE;
};

QList<RoadsLines> readRoadsLines()
{
    QList<RoadsLines> out;
    const QStringList files = configCandidates(QStringLiteral("Roads.txt"));
    for (const QString &path : files) {
        SimpleFile simple;
        if (!simple.read(path))
            throw Error(InternalError, QStringLiteral("Error reading %1: %2").arg(QDir::toNativeSeparators(path), simple.errorString()));
        for (const SimpleFileBlock &block : simple.blocks) {
            if (block.name != QLatin1String("lines"))
                continue;
            RoadsLines l;
            l.name = block.value("name");
            const int i = block.findBlock(QStringLiteral("inner")), o = block.findBlock(QStringLiteral("outer"));
            if (i >= 0) { l.innerNS = block.blocks.at(i).value("ns"); l.innerWE = block.blocks.at(i).value("we"); }
            if (o >= 0) { l.outerNS = block.blocks.at(o).value("ns"); l.outerWE = block.blocks.at(o).value("we"); }
            out << l;
        }
        if (!out.isEmpty())
            break;
    }
    return out;
}

bool linesParam(const QJsonValue &v, RoadsLines &out)
{
    if (v.isUndefined() || v.isNull() || (v.isBool() && !v.toBool()))
        return false;
    QString name;
    if (v.isString())
        name = v.toString();
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        out.innerNS = o.value(L("innerNS")).toString();
        out.innerWE = o.value(L("innerWE")).toString();
        out.outerNS = o.value(L("outerNS")).toString();
        out.outerWE = o.value(L("outerWE")).toString();
        if (!out.innerNS.isEmpty() || !out.innerWE.isEmpty())
            return true;
        name = o.value(L("name")).toString();
    }
    const QList<RoadsLines> all = readRoadsLines();
    if (all.isEmpty())
        throw Error(NotFound, QStringLiteral("Roads.txt has no lines; pass lines as {innerNS, innerWE, outerNS, outerWE}"));
    if (name.isEmpty() || v.isBool()) {
        out = all.first();
        return true;
    }
    for (const RoadsLines &l : all) {
        if (normalized(l.name) == normalized(name)) {
            out = l;
            return true;
        }
    }
    QStringList names;
    for (const RoadsLines &l : all)
        names << l.name;
    throw Error(NotFound, QStringLiteral("Unknown lines '%1'. Available: %2").arg(name, names.join(QStringLiteral(", "))));
}

struct RoadJob
{
    QVector<QRect> asphalt;
    QVector<QRect> sidewalk;
    QSet<QPair<quint64, int>> openEdges;
    struct LineRun { bool horizontal; int fixed; int from; int to; };
    QVector<LineRun> lines;
};

void addEndCap(RoadJob &job, bool horizontalRoad, int at, int lo, int hi, bool atStartSide)
{
    for (int i = lo; i < hi; ++i) {
        if (horizontalRoad) {
            if (atStartSide)
                job.openEdges.insert(qMakePair(cellKey(at, i + 1), 3));
            else
                job.openEdges.insert(qMakePair(cellKey(at, i), 1));
        } else {
            if (atStartSide)
                job.openEdges.insert(qMakePair(cellKey(i, at), 0));
            else
                job.openEdges.insert(qMakePair(cellKey(i + 1, at), 2));
        }
    }
}

QJsonValue buildRoad(Server *s, MapDocument *doc, const QJsonObject &p, Context &ctx, const RoadJob &job,
                     int width, int sidewalk, const QHash<quint64, QString> &extraFloor = QHash<quint64, QString>(),
                     bool allowCurb = true)
{
    const int level = intParam(p, "level", 0);
    const int seed = intParam(p, "seed", 1);
    QJsonArray tiles = p.value(L("tiles")).toArray();
    const QString walkTile = stringParam(p, "sidewalkTile", QStringLiteral("floors_exterior_tilesandstone_01_0"));
    QRect all;
    for (const QRect &r : job.sidewalk) all |= r;
    for (const QRect &r : job.asphalt) all |= r;
    if (!all.isEmpty())
        checkRect(doc, all.x(), all.y(), all.width(), all.height());

    TileResolver res(doc->map());
    Canvas cv(doc, &res);

    QString curbStyle;
    bool wantCurb = sidewalk > 0;
    const QJsonValue curbV = p.value(L("curb"));
    if (curbV.isBool()) wantCurb = curbV.toBool();
    else if (curbV.isString()) { wantCurb = true; curbStyle = curbV.toString(); }
    RoadsLines lines;
    const bool wantLines = linesParam(p.value(L("lines")), lines);

    auto callBuild = [&](const QRect &r, const QJsonArray &t) {
        QJsonObject q;
        q.insert(L("x"), r.x()); q.insert(L("y"), r.y());
        q.insert(L("length"), r.width()); q.insert(L("width"), r.height());
        q.insert(L("direction"), L("ew"));
        q.insert(L("sidewalk"), 0);
        q.insert(L("level"), level);
        q.insert(L("seed"), seed);
        if (!t.isEmpty()) q.insert(L("tiles"), t);
        q.insert(L("label"), ctx.label);
        if (ctx.dryRun) q.insert(L("dryRun"), true);
        s->call(QStringLiteral("road.build"), q);
    };
    if (sidewalk > 0)
        for (const QRect &r : job.sidewalk)
            callBuild(r, QJsonArray{walkTile});
    for (const QRect &r : job.asphalt)
        callBuild(r, tiles);

    QJsonObject result;
    int curbSegments = 0;
    for (auto it = extraFloor.constBegin(); it != extraFloor.constEnd(); ++it) {
        const QPoint c = keyCell(it.key());
        checkRect(doc, c.x(), c.y(), 1, 1);
        cv.set(levelLayer(level, "Floor"), c.x(), c.y(), res.resolve(it.value()));
        all |= QRect(c, QSize(1, 1));
    }
    if (wantCurb && !allowCurb) {
        result.insert(L("curbSkipped"), L("diagonal segments have no curb pieces"));
        wantCurb = false;
    }
    if (wantCurb && level == 0) {
        Owned<Curb> curbsOwned;
        readStyles<Curb, CurbFile>(QStringLiteral("Curbs.txt"), curbsOwned, &CurbFile::read, &CurbFile::takeCurbs);
        Curb *curb = findStyle(curbsOwned.list, curbStyle, "Curbs.txt");
        const QString layer = defaultLayer(doc->map(), curb->mLayer, stringParam(p, "curbLayer", QString()),
                                           QStringList() << QStringLiteral("0_Curbs") << QStringLiteral("0_FloorOverlay"));
        CurbEngine engine(doc, &cv, layer, resolveStyleTiles(res, curb->mTileNames, reinterpret_cast<Tile*>(quintptr(-1))),
                          boolParam(p, "suppressBlend", false));
        QSet<quint64> cells;
        for (const QRect &r : job.asphalt)
            for (int y = r.top(); y <= r.bottom(); ++y)
                for (int x = r.left(); x <= r.right(); ++x)
                    cells.insert(cellKey(x, y));
        curbSegments = drawCurbChains(engine, boundaryChains(cells, job.openEdges), boolParam(p, "curbSwap", false));
        result.insert(L("curbStyle"), curb->mLabel);
        result.insert(L("curbLayer"), layer);
        if (!ctx.dryRun)
            pushNoBlend(doc, engine.noBlendRgn);
    }
    int lineTiles = 0;
    if (wantLines) {
        const QString layer = stringParam(p, "linesLayer", levelLayer(level, "FloorOverlay"));
        Tile *iNS = res.resolve(lines.innerNS), *iWE = res.resolve(lines.innerWE);
        Tile *oNS = res.resolve(lines.outerNS), *oWE = res.resolve(lines.outerWE);
        for (const RoadJob::LineRun &run : job.lines) {
            for (int i = run.from; i < run.to; ++i) {
                if (run.horizontal) {
                    if (iWE) { cv.set(layer, i, run.fixed, iWE); ++lineTiles; }
                    if (oWE && width > 1) { cv.set(layer, i, run.fixed - 1, oWE); ++lineTiles; }
                } else {
                    if (iNS) { cv.set(layer, run.fixed, i, iNS); ++lineTiles; }
                    if (oNS && width > 1) { cv.set(layer, run.fixed - 1, i, oNS); ++lineTiles; }
                }
            }
        }
        result.insert(L("lines"), lines.name.isEmpty() ? L("custom") : lines.name);
        result.insert(L("linesLayer"), layer);
    }
    if (!ctx.dryRun)
        cv.apply(ctx.label);
    int asphaltCells = 0, walkCells = 0;
    QRegion a, w;
    for (const QRect &r : job.asphalt) a += r;
    for (const QRect &r : job.sidewalk) w += r;
    asphaltCells = regionArea(a);
    walkCells = sidewalk > 0 ? regionArea(w - a) : 0;
    if (ctx.dryRun)
        result.insert(L("dryRun"), true);
    result.insert(L("asphaltTiles"), asphaltCells);
    result.insert(L("sidewalkTiles"), walkCells);
    result.insert(L("curbSegments"), curbSegments);
    result.insert(L("lineTiles"), lineTiles);
    result.insert(L("overlay"), cv.summary());
    result.insert(L("bounds"), rectJson(all));
    if (!ctx.dryRun)
        followEdit(doc, all.center().x(), all.center().y());
    return result;
}

void registerAll(Server *s)
{
    const QJsonObject region = regionProps();

    s->addMethod(L("terrain.types"), L("Terrain types (BMP rules) the map uses, or Rules.txt from the configuration folder when the map has none yet."), false,
                 QJsonObject(), [](const QJsonObject &, Context &) -> QJsonValue {
        MapDocument *doc = requireDoc();
        BmpRulesView v;
        loadBmpRules(doc, v, false);
        QJsonArray list;
        for (BmpRule *rule : v.rules) {
            QJsonObject o;
            o.insert(L("type"), rule->label.trimmed());
            o.insert(L("bmp"), rule->bitmapIndex);
            o.insert(L("color"), colorName(rule->color));
            o.insert(L("layer"), rule->targetLayer);
            o.insert(L("tiles"), QJsonArray::fromStringList(v.ruleTiles(rule)));
            if (rule->obsolete) o.insert(L("obsolete"), true);
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("source"), v.source);
        r.insert(L("types"), list);
        r.insert(L("blends"), v.blends.size());
        return r;
    });

    s->addMethod(L("ground.styles"), L("Styles from Curbs.txt, Edges.txt, Fences.txt and Roads.txt (traffic lines)."), false,
                 QJsonObject(), [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonObject r;
        auto labels = [](const auto &list) {
            QJsonArray a;
            for (auto *x : list) {
                QJsonObject o;
                o.insert(L("label"), x->mLabel);
                if (!x->mLayer.isEmpty()) o.insert(L("layer"), x->mLayer);
                a.append(o);
            }
            return a;
        };
        try { Owned<Curb> c; readStyles<Curb, CurbFile>(QStringLiteral("Curbs.txt"), c, &CurbFile::read, &CurbFile::takeCurbs); r.insert(L("curbs"), labels(c.list)); }
        catch (const Error &e) { r.insert(L("curbsError"), e.message); }
        try { Owned<Edges> c; readStyles<Edges, EdgeFile>(QStringLiteral("Edges.txt"), c, &EdgeFile::read, &EdgeFile::takeEdges); r.insert(L("edges"), labels(c.list)); }
        catch (const Error &e) { r.insert(L("edgesError"), e.message); }
        try { Owned<Fence> c; readStyles<Fence, FenceFile>(QStringLiteral("Fences.txt"), c, &FenceFile::read, &FenceFile::takeFences); r.insert(L("fences"), labels(c.list)); }
        catch (const Error &e) { r.insert(L("fencesError"), e.message); }
        try {
            QJsonArray a;
            for (const RoadsLines &l : readRoadsLines()) a.append(l.name);
            r.insert(L("lines"), a);
        } catch (const Error &e) { r.insert(L("linesError"), e.message); }
        return r;
    });

    const QJsonObject terrainProps = merged(region, props({
        {"type", T("string", "Terrain type: Rules.txt label (\"Dark Grass\", \"darkgrass\"), alias or tile name; \"none\" clears")},
        {"color", T("string", "Or the BMP color: \"#RRGGBB\", \"r g b\" or [r, g, b]")},
        {"rows", arrayOf("string", "Rows of characters from (x, y); each char is looked up in legend; '.' and ' ' skip")},
        {"legend", T("object", "char -> type or color")},
        {"seed", T("integer", "Re-seed the tile variation of the painted cells (same seed, same tiles)")},
        {"apply", T("boolean", "Also bake the result into the tile layers (BMP To Layers). Default false")}}));

    s->addMethod(L("terrain.paint"), L("Paint terrain into the map BMP by type or color; TileZed's BmpBlender then picks the tiles and blends "
                                       "(Rules.txt + Blends.txt), as the BMP brush does. Loads the configuration's rules when the map has none. One undo step."), true,
                 schemaObject(terrainProps), [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        return paintTerrain(requireDoc(), p, ctx, -1);
    });

    QJsonObject bmpPaintProps = terrainProps;
    bmpPaintProps.insert(L("bmp"), T("integer", "0 = ground BMP, 1 = vegetation BMP"));
    s->addMethod(L("bmp.paint"), L("Paint a region of BMP 0 or 1 with a color or terrain type (blends recalculated). One undo step."), true,
                 schemaObject(bmpPaintProps, req({"bmp"})), [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const int bmp = intParam(p, "bmp");
        if (bmp < 0 || bmp > 1)
            throw Error(InvalidParams, QStringLiteral("bmp must be 0 or 1"));
        return paintTerrain(requireDoc(), p, ctx, bmp);
    });

    s->addMethod(L("bmp.fill"), L("Flood fill in BMP 0 or 1 from x,y (connected pixels of the same color), like the BMP bucket. One undo step."), true,
                 schemaObject(props({{"bmp", T("integer")}, {"x", T("integer")}, {"y", T("integer")},
                                     {"type", T("string")}, {"color", T("string")},
                                     {"within", T("object", "Optional {x, y, w, h} limit")}}), req({"bmp", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int bmp = intParam(p, "bmp"), x = intParam(p, "x"), y = intParam(p, "y");
        if (bmp < 0 || bmp > 1)
            throw Error(InvalidParams, QStringLiteral("bmp must be 0 or 1"));
        checkRect(doc, x, y, 1, 1);
        BmpRulesView rules;
        loadBmpRules(doc, rules, !ctx.dryRun);
        const Terrain t = resolveTerrain(rules, p.value(L("type")), p.value(L("color")), bmp);
        const QRgb old = doc->map()->bmp(bmp).pixel(x, y);
        QRegion rgn;
        if (old != t.color) {
            std::unique_ptr<BmpFloodFill> fill(new BmpFloodFill);
            fill->mImage = doc->map()->bmp(bmp).image().copy();
            fill->mRegion = QRegion();
            fill->floodFillScanlineStack(x, y, t.color, old);
            rgn = fill->mRegion;
        }
        if (p.contains(L("within"))) {
            const QRect w = rectParam(p.value(L("within")), QStringLiteral("within"));
            rgn &= w;
        }
        const int n = paintBmp(doc, bmp, rgn, t.color, !ctx.dryRun);
        QJsonObject r = terrainResult(t);
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        r.insert(L("pixels"), n);
        r.insert(L("bounds"), rectJson(rgn.boundingRect()));
        addRulesInfo(r, rules);
        if (!ctx.dryRun) followEdit(doc, x, y);
        return r;
    });

    s->addMethod(L("bmp.rules"), L("Without path: the map's BMP rules (file, rule and alias counts, aliases, colors per BMP). "
                                   "With path: load that Rules.txt into the map (BMP settings), like Import Rules in the BMP tool. One undo step."), true,
                 schemaObject(props({{"path", T("string", "Rules.txt to load into the map; omit to read the current rules")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString path = stringParam(p, "path", QString());
        Owned<BmpAlias> ownAliases;
        Owned<BmpRule> ownRules;
        QList<BmpAlias*> aliases = doc->map()->bmpSettings()->aliases();
        QList<BmpRule*> rules = doc->map()->bmpSettings()->rules();
        QString file = doc->map()->bmpSettings()->rulesFile();
        if (!path.isEmpty()) {
            if (!QFileInfo(path).isFile())
                throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(path)));
            BmpRulesFile rf;
            if (!rf.read(path))
                throw Error(InvalidParams, QStringLiteral("Error reading %1: %2").arg(QDir::toNativeSeparators(path), rf.errorString()));
            ownAliases.list = rf.aliasesCopy();
            ownRules.list = rf.rulesCopy();
            aliases = ownAliases.list;
            rules = ownRules.list;
            file = path;
            if (!ctx.dryRun)
                doc->undoStack()->push(new SetBmpRules(doc, path, rf.aliasesCopy(), rf.rulesCopy()));
        }
        QJsonObject r;
        r.insert(L("file"), QDir::toNativeSeparators(file));
        r.insert(L("rules"), rules.size());
        r.insert(L("aliasCount"), aliases.size());
        QJsonArray aliasList;
        for (BmpAlias *a : aliases) {
            QJsonObject o;
            o.insert(L("name"), a->name);
            o.insert(L("tiles"), a->tiles.size());
            aliasList.append(o);
        }
        r.insert(L("aliases"), aliasList);
        QJsonArray colors;
        QSet<QString> seen;
        for (BmpRule *rule : rules) {
            const QString key = QString::number(rule->bitmapIndex) + colorName(rule->color);
            if (seen.contains(key))
                continue;
            seen.insert(key);
            QJsonObject o;
            o.insert(L("bmp"), rule->bitmapIndex);
            o.insert(L("color"), colorName(rule->color));
            o.insert(L("label"), rule->label.trimmed());
            if (rule->obsolete) o.insert(L("obsolete"), true);
            colors.append(o);
        }
        r.insert(L("colors"), colors);
        if (!path.isEmpty()) {
            r.insert(L("loaded"), !ctx.dryRun);
            if (ctx.dryRun) r.insert(L("dryRun"), true);
        }
        return r;
    });

    s->addMethod(L("bmp.blends"), L("Without path: the map's BMP blends (file, count, per layer, directions). "
                                    "With path: load that Blends.txt into the map (BMP settings), using the map's aliases. One undo step."), true,
                 schemaObject(props({{"path", T("string", "Blends.txt to load into the map; omit to read the current blends")},
                                     {"list", T("boolean", "Also list every blend (layer, main, blend, dir). Default false")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QString path = stringParam(p, "path", QString());
        Owned<BmpBlend> ownBlends;
        QList<BmpBlend*> blends = doc->map()->bmpSettings()->blends();
        QString file = doc->map()->bmpSettings()->blendsFile();
        if (!path.isEmpty()) {
            if (!QFileInfo(path).isFile())
                throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(path)));
            BmpBlendsFile bf;
            if (!bf.read(path, doc->map()->bmpSettings()->aliases()))
                throw Error(InvalidParams, QStringLiteral("Error reading %1: %2").arg(QDir::toNativeSeparators(path), bf.errorString()));
            ownBlends.list = bf.blendsCopy();
            blends = ownBlends.list;
            file = path;
            if (!ctx.dryRun)
                doc->undoStack()->push(new SetBmpBlends(doc, path, bf.blendsCopy()));
        }
        QJsonObject r;
        r.insert(L("file"), QDir::toNativeSeparators(file));
        r.insert(L("count"), blends.size());
        QMap<QString, int> perLayer;
        QMap<QString, int> perDir;
        QSet<QString> mainTiles;
        QJsonArray list;
        const bool wantList = boolParam(p, "list", false);
        for (BmpBlend *b : blends) {
            perLayer[b->targetLayer]++;
            perDir[b->dirAsString()]++;
            mainTiles.insert(b->mainTile);
            if (wantList) {
                QJsonObject o;
                o.insert(L("layer"), b->targetLayer);
                o.insert(L("main"), b->mainTile);
                o.insert(L("blend"), b->blendTile);
                o.insert(L("dir"), b->dirAsString());
                if (!b->ExclusionList.isEmpty()) o.insert(L("exclude"), QJsonArray::fromStringList(b->ExclusionList));
                if (!b->exclude2.isEmpty()) o.insert(L("exclude2"), QJsonArray::fromStringList(b->exclude2));
                list.append(o);
            }
        }
        QJsonObject layers;
        for (auto it = perLayer.constBegin(); it != perLayer.constEnd(); ++it)
            layers.insert(it.key(), it.value());
        QJsonObject dirs;
        for (auto it = perDir.constBegin(); it != perDir.constEnd(); ++it)
            dirs.insert(it.key(), it.value());
        r.insert(L("layers"), layers);
        r.insert(L("directions"), dirs);
        r.insert(L("mainTiles"), mainTiles.size());
        if (wantList) r.insert(L("blends"), list);
        if (!path.isEmpty()) {
            r.insert(L("loaded"), !ctx.dryRun);
            if (ctx.dryRun) r.insert(L("dryRun"), true);
        }
        return r;
    });

    s->addMethod(L("bmp.fromImage"), L("Copy an image into BMP 0 or 1 at x,y (pixel = BMP color). Transparent pixels are skipped; colors "
                                       "without a rule are skipped unless allColors. One undo step."), true,
                 schemaObject(props({{"bmp", T("integer")}, {"path", T("string", "PNG/BMP file")},
                                     {"x", T("integer")}, {"y", T("integer")},
                                     {"allColors", T("boolean", "Copy colors that have no rule too")}}), req({"bmp", "path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const int bmp = intParam(p, "bmp");
        if (bmp < 0 || bmp > 1)
            throw Error(InvalidParams, QStringLiteral("bmp must be 0 or 1"));
        const QString path = stringParam(p, "path");
        QImage image(path);
        if (image.isNull())
            throw Error(InvalidParams, QStringLiteral("Could not read image %1").arg(QDir::toNativeSeparators(path)));
        image = image.convertToFormat(QImage::Format_ARGB32);
        const int ox = intParam(p, "x", 0), oy = intParam(p, "y", 0);
        checkRect(doc, ox, oy, image.width(), image.height());
        BmpRulesView rules;
        loadBmpRules(doc, rules, !ctx.dryRun);
        QSet<QRgb> known;
        known.insert(qRgb(0, 0, 0));
        for (BmpRule *rule : rules.rules)
            if (rule->bitmapIndex == bmp)
                known.insert(rule->color | 0xff000000u);
        const bool all = boolParam(p, "allColors", false);
        const QImage &cur = doc->map()->bmp(bmp).rimage();
        QVector<QPoint> cells;
        QHash<QRgb, int> perColor;
        int skipped = 0;
        for (int yy = 0; yy < image.height(); ++yy) {
            for (int xx = 0; xx < image.width(); ++xx) {
                const QRgb px = image.pixel(xx, yy);
                if (qAlpha(px) == 0)
                    continue;
                const QRgb c = px | 0xff000000u;
                if (!all && !known.contains(c)) { ++skipped; continue; }
                image.setPixel(xx, yy, c);
                if (cur.pixel(ox + xx, oy + yy) == c)
                    continue;
                cells << QPoint(ox + xx, oy + yy);
                ++perColor[c];
            }
        }
        const QRegion rgn = cellsRegion(cells);
        if (!ctx.dryRun && !rgn.isEmpty())
            doc->undoStack()->push(new PaintBMP(doc, bmp, ox, oy, image, rgn));
        QJsonObject r;
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        r.insert(L("pixels"), cells.size());
        r.insert(L("skippedUnknownColors"), skipped);
        QJsonObject colors;
        for (auto it = perColor.begin(); it != perColor.end(); ++it)
            colors.insert(colorName(it.key()), it.value());
        r.insert(L("colors"), colors);
        addRulesInfo(r, rules);
        if (!ctx.dryRun) followEdit(doc, ox + image.width() / 2, oy + image.height() / 2);
        return r;
    });

    s->addMethod(L("bmp.noBlend"), L("Turn the BMP NoBlend flag on or off in a region (blend layers), like the Prevent Blending tool. "
                                     "Turning it on also erases blend tiles drawn there. One undo step."), true,
                 schemaObject(merged(region, props({{"on", T("boolean", "Default true")},
                                                    {"layers", arrayOf("string", "Blend layers; default all of them")}}))),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRegion rgn = requireRegion(doc, p);
        const bool on = boolParam(p, "on", true);
        BmpBlender *blender = doc->mapComposite()->bmpBlender();
        QStringList layers;
        for (const QJsonValue &v : p.value(L("layers")).toArray())
            layers << v.toString();
        if (layers.isEmpty())
            layers = blender->blendLayers();
        if (layers.isEmpty())
            throw Error(InvalidParams, QStringLiteral("The map has no blend layers (load Blends.txt first, e.g. with terrain.paint)"));
        const QSet<Tile*> blendTiles = blender->knownBlendTiles();
        QMap<QString, QRegion> flags;
        QJsonObject erased;
        for (const QString &name : layers) {
            if (!blender->blendLayers().contains(name))
                throw Error(InvalidParams, QStringLiteral("%1 is not a blend layer").arg(name));
            flags.insert(name, rgn);
            if (!on)
                continue;
            TileLayer *tl = findTileLayer(doc->map(), name);
            if (!tl)
                continue;
            QRegion eraseRgn;
            for (const QRect &r : rgn)
                for (int y = r.top(); y <= r.bottom(); ++y)
                    for (int x = r.left(); x <= r.right(); ++x)
                        if (tl->contains(x, y) && blendTiles.contains(tl->cellAt(x, y).tile))
                            eraseRgn += QRect(x, y, 1, 1);
            if (!eraseRgn.isEmpty()) {
                erased.insert(name, regionArea(eraseRgn));
                if (!ctx.dryRun)
                    doc->undoStack()->push(new EraseTiles(doc, tl, eraseRgn));
            }
        }
        if (!ctx.dryRun)
            pushNoBlend(doc, flags, on);
        QJsonObject r;
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        r.insert(L("on"), on);
        r.insert(L("layers"), QJsonArray::fromStringList(layers));
        r.insert(L("cells"), regionArea(rgn));
        r.insert(L("erasedBlendTiles"), erased);
        return r;
    });

    s->addMethod(L("bmp.apply"), L("BMP To Layers: put the tiles the BmpBlender made into the real tile layers and clear the BMP pixels "
                                   "(region, default whole map). One undo step."), true,
                 schemaObject(region), [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRegion rgn = regionOrMap(doc, p);
        const QRgb black = qRgb(0, 0, 0);
        const QRegion paintRgn = bmpPixelsDifferent(doc->map(), 0, rgn, black) | bmpPixelsDifferent(doc->map(), 1, rgn, black);
        if (!ctx.dryRun && !paintRgn.isEmpty()) {
            doc->mapComposite()->bmpBlender()->flush(paintRgn.boundingRect().adjusted(-3, -3, 3, 3));
            doc->undoStack()->push(new BmpToLayers(doc, paintRgn, false));
        }
        QJsonObject r;
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        r.insert(L("pixels"), regionArea(paintRgn));
        if (!paintRgn.isEmpty()) r.insert(L("bounds"), rectJson(paintRgn.boundingRect()));
        return r;
    });

    s->addMethod(L("blend.cleanup"), L("Erase blend tiles in level 0 layers that the BmpBlender would not place there (orphans, "
                                       "overlapping or duplicated blends), the same test the BMP brush uses. NoBlend cells are kept. One undo step."), true,
                 schemaObject(merged(region, props({{"list", T("boolean", "Return the removed tiles (max 500)")}}))),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRegion rgn = regionOrMap(doc, p);
        Map *orig = doc->map();
        Map map(orig->orientation(), orig->width(), orig->height(), orig->tileWidth(), orig->tileHeight());
        map.rbmpSettings()->clone(*orig->bmpSettings());
        BmpRulesView rules;
        loadBmpRules(doc, rules, false);
        if (orig->bmpSettings()->rules().isEmpty()) {
            map.rbmpSettings()->setAliases(rules.ownAliases.list);
            map.rbmpSettings()->setRules(rules.ownRules.list);
            rules.ownAliases.list.clear();
            rules.ownRules.list.clear();
        }
        if (orig->bmpSettings()->blends().isEmpty() && !rules.ownBlends.list.isEmpty()) {
            map.rbmpSettings()->setBlends(rules.ownBlends.list);
            rules.ownBlends.list.clear();
        }
        for (Tileset *ts : orig->tilesets())
            map.addTileset(ts);
        const int index = orig->indexOfLayer(QLatin1String("0_Floor"));
        if (index != -1)
            map.addLayer(orig->layerAt(index)->clone());
        const QRect bounds = rgn.boundingRect().adjusted(-3, -3, 3, 3) & QRect(QPoint(), orig->size());
        for (int y = bounds.top(); y <= bounds.bottom(); ++y)
            for (int x = bounds.left(); x <= bounds.right(); ++x)
                map.rbmpMain().setPixel(x, y, orig->bmpMain().pixel(x, y));
        BmpBlender blender(&map);
        blender.setHack(true);
        blender.setUseBlendCandidateIndex(false);
        const QRect r = rgn.boundingRect();
        blender.tilesToPixels(r.left() - 2, r.top() - 2, r.right() + 2, r.bottom() + 2);
        blender.flush(r);
        const QSet<Tile*> blendTiles = blender.knownBlendTiles();
        QJsonObject perLayer;
        QJsonArray removed;
        int total = 0;
        if (CompositeLayerGroup *lg = doc->mapComposite()->layerGroupForLevel(0)) {
            for (TileLayer *tl : lg->layers()) {
                MapNoBlend *noBlend = orig->noBlends().isEmpty() ? nullptr : orig->noBlend(tl->nameWithPrefix());
                QRegion eraseRgn;
                for (const QRect &rc : rgn) {
                    for (int y = rc.top(); y <= rc.bottom(); ++y) {
                        for (int x = rc.left(); x <= rc.right(); ++x) {
                            if (!tl->contains(x, y))
                                continue;
                            Tile *tile = tl->cellAt(x, y).tile;
                            if (!tile || !blendTiles.contains(tile))
                                continue;
                            if (noBlend && noBlend->get(x, y))
                                continue;
                            if (blender.expectTile(tl->name(), x, y, tile))
                                continue;
                            eraseRgn += QRect(x, y, 1, 1);
                            if (removed.size() < 500 && boolParam(p, "list", false)) {
                                QJsonObject o;
                                o.insert(L("x"), x); o.insert(L("y"), y);
                                o.insert(L("layer"), tl->nameWithPrefix());
                                o.insert(L("tile"), BTMgr::nameForTile(tile));
                                removed.append(o);
                            }
                        }
                    }
                }
                if (eraseRgn.isEmpty())
                    continue;
                total += regionArea(eraseRgn);
                perLayer.insert(tl->nameWithPrefix(), regionArea(eraseRgn));
                if (!ctx.dryRun)
                    doc->undoStack()->push(new EraseTiles(doc, tl, eraseRgn));
            }
        }
        QJsonObject res;
        if (ctx.dryRun) res.insert(L("dryRun"), true);
        res.insert(L("removed"), total);
        res.insert(L("layers"), perLayer);
        if (boolParam(p, "list", false)) res.insert(L("tiles"), removed);
        return res;
    });

    s->addMethod(L("curb.draw"), L("Draw a curb along a path of grid-line vertices with the Curbs.txt pieces (corners and joins picked "
                                   "like the Draw Curb tool), plus optional sunken (lowered) parts. One undo step."), true,
                 schemaObject(props({{"style", T("string", "Curbs.txt label; default the first")},
                                     {"path", arrayOf("array", "Vertices [[x, y], ...] on tile grid lines; horizontal/vertical segments, x or y may be .5")},
                                     {"side", T("string", "near (default) or far piece set")},
                                     {"sunken", arrayOf("array", "Lowered parts: [x, y] curb tile (3 tiles centered on it) or [[x0, y0], [x1, y1]]")},
                                     {"sunkenLength", T("integer", "Length for single-point sunken parts, default 3")},
                                     {"layer", T("string", "Default: style layer, else 0_Curbs, else 0_FloorOverlay")},
                                     {"suppressBlend", T("boolean", "Erase blend tiles under the curb and set NoBlend (tool option). Default false")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QVector<QPointF> path;
        const QJsonArray a = p.value(L("path")).toArray();
        for (int i = 0; i < a.size(); ++i) {
            const QPointF pt = pointParam(a.at(i), QStringLiteral("path[%1]").arg(i));
            if (pt.x() * 2 != qFloor(pt.x() * 2) || pt.y() * 2 != qFloor(pt.y() * 2))
                throw Error(InvalidParams, QStringLiteral("path[%1]: coordinates must be whole or .5").arg(i));
            if (pt.x() < 0 || pt.y() < 0 || pt.x() > doc->map()->width() || pt.y() > doc->map()->height())
                throw Error(OutOfBounds, QStringLiteral("path[%1] is outside the map").arg(i));
            path << pt;
        }
        if (path.size() < 2)
            throw Error(InvalidParams, QStringLiteral("path needs at least 2 points"));
        for (int i = 0; i + 1 < path.size(); ++i) {
            const QPointF s0 = path.at(i), s1 = path.at(i + 1);
            if (s0 == s1 || (s0.x() != s1.x() && s0.y() != s1.y()))
                throw Error(InvalidParams, QStringLiteral("path segment %1 must be horizontal or vertical").arg(i));
            if ((s0.y() == s1.y() && s0.y() != qFloor(s0.y())) || (s0.x() == s1.x() && s0.x() != qFloor(s0.x())))
                throw Error(InvalidParams, QStringLiteral("path segment %1 must lie on a grid line (whole x or y)").arg(i));
        }
        const QString side = stringParam(p, "side", QStringLiteral("near")).toLower();
        if (side != QLatin1String("near") && side != QLatin1String("far"))
            throw Error(InvalidParams, QStringLiteral("side must be near or far"));
        Owned<Curb> owned;
        readStyles<Curb, CurbFile>(QStringLiteral("Curbs.txt"), owned, &CurbFile::read, &CurbFile::takeCurbs);
        Curb *curb = findStyle(owned.list, stringParam(p, "style", QString()), "Curbs.txt");
        const QString layer = defaultLayer(doc->map(), curb->mLayer, stringParam(p, "layer", QString()),
                                           QStringList() << QStringLiteral("0_Curbs") << QStringLiteral("0_FloorOverlay"));
        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        CurbEngine engine(doc, &cv, layer, resolveStyleTiles(res, curb->mTileNames, reinterpret_cast<Tile*>(quintptr(-1))),
                          boolParam(p, "suppressBlend", false));
        for (int i = 0; i + 1 < path.size(); ++i)
            engine.drawLine(path.at(i), path.at(i + 1), side == QLatin1String("far"));
        const int sunkenLen = qMax(2, intParam(p, "sunkenLength", 3));
        int sunken = 0;
        const QJsonArray sk = p.value(L("sunken")).toArray();
        for (int i = 0; i < sk.size(); ++i) {
            const QJsonArray item = sk.at(i).toArray();
            QPoint a0, a1;
            if (item.size() == 2 && item.at(0).isArray()) {
                a0 = intPoint(item.at(0), QStringLiteral("sunken[%1][0]").arg(i));
                a1 = intPoint(item.at(1), QStringLiteral("sunken[%1][1]").arg(i));
                if (a0 == a1 || (a0.x() != a1.x() && a0.y() != a1.y()))
                    throw Error(InvalidParams, QStringLiteral("sunken[%1] must be a horizontal or vertical range").arg(i));
            } else {
                const QPoint c = intPoint(sk.at(i), QStringLiteral("sunken[%1]").arg(i));
                Tile *t = cv.at(layer, c.x(), c.y());
                const int lo = (sunkenLen - 1) / 2;
                if (engine.isHorizontalCurb(t)) { a0 = QPoint(c.x() - lo, c.y()); a1 = QPoint(a0.x() + sunkenLen - 1, c.y()); }
                else if (engine.isVerticalCurb(t)) { a0 = QPoint(c.x(), c.y() - lo); a1 = QPoint(c.x(), a0.y() + sunkenLen - 1); }
                else throw Error(InvalidParams, QStringLiteral("sunken[%1]: no straight curb tile at %2,%3").arg(i).arg(c.x()).arg(c.y()));
            }
            engine.raiseLower(QPointF(a0) + QPointF(0.5, 0.5), QPointF(a1) + QPointF(0.5, 0.5));
            ++sunken;
        }
        QJsonObject r = cv.summary();
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
        } else {
            cv.apply(ctx.label);
            pushNoBlend(doc, engine.noBlendRgn);
            if (!cv.bounds().isEmpty()) followEdit(doc, cv.bounds().center().x(), cv.bounds().center().y());
        }
        r.insert(L("style"), curb->mLabel);
        r.insert(L("layer"), layer);
        r.insert(L("segments"), path.size() - 1);
        r.insert(L("sunken"), sunken);
        r.insert(L("noBlend"), regionsJson(engine.noBlendRgn));
        return r;
    });

    s->addMethod(L("edge.draw"), L("Draw Edges.txt edges (w/n/e/s plus inner and outer corners, like the Draw Edge tool) around a region, "
                                   "or along a path of tile cells. One undo step."), true,
                 schemaObject(merged(region, props({{"style", T("string", "Edges.txt label; default the first")},
                                                    {"path", arrayOf("array", "Tile cells [[x, y], ...]; horizontal/vertical segments")},
                                                    {"side", T("string", "For path: edge side, 'n' or 's' for horizontal and 'w' or 'e' for vertical segments, e.g. \"nw\" (default)")},
                                                    {"dash", arrayOf("integer", "[length, gap] for dashed edges")},
                                                    {"layer", T("string", "Default: style layer, else 0_FloorOverlay")},
                                                    {"suppressBlend", T("boolean", "Erase blend tiles under and set NoBlend. Default false")}}))),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        Owned<Edges> owned;
        readStyles<Edges, EdgeFile>(QStringLiteral("Edges.txt"), owned, &EdgeFile::read, &EdgeFile::takeEdges);
        Edges *style = findStyle(owned.list, stringParam(p, "style", QString()), "Edges.txt");
        const QString layer = defaultLayer(doc->map(), style->mLayer, stringParam(p, "layer", QString()),
                                           QStringList() << QStringLiteral("0_FloorOverlay"));
        int dashLen = 0, dashGap = 0;
        const QJsonArray dash = p.value(L("dash")).toArray();
        if (dash.size() == 2) { dashLen = dash.at(0).toInt(); dashGap = dash.at(1).toInt(); }
        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        EdgeEngine engine(doc, &cv, layer, resolveStyleTiles(res, style->mTileNames, reinterpret_cast<Tile*>(quintptr(-1))),
                          boolParam(p, "suppressBlend", false), dashLen, dashGap);
        int runs = 0;
        if (p.contains(L("path"))) {
            const QVector<QPoint> path = intPath(p, "path", 2);
            checkAxisPath(path, "path");
            for (const QPoint &c : path)
                checkRect(doc, c.x(), c.y(), 1, 1);
            const QString side = stringParam(p, "side", QStringLiteral("nw")).toLower();
            const EdgeEngine::Edge h = side.contains(QLatin1Char('s')) ? EdgeEngine::EdgeS : EdgeEngine::EdgeN;
            const EdgeEngine::Edge v = side.contains(QLatin1Char('e')) ? EdgeEngine::EdgeE : EdgeEngine::EdgeW;
            for (int i = 0; i + 1 < path.size(); ++i) {
                const QPoint a = path.at(i), b = path.at(i + 1);
                engine.drawEdge(a.x(), a.y(), b.x(), b.y(), a.y() == b.y() ? h : v);
                ++runs;
            }
        } else {
            const QRegion rgn = requireRegion(doc, p);
            auto in = [&rgn](int x, int y) { return rgn.contains(QPoint(x, y)); };
            const QRect b = rgn.boundingRect();
            const EdgeEngine::Edge order[4] = { EdgeEngine::EdgeN, EdgeEngine::EdgeS, EdgeEngine::EdgeW, EdgeEngine::EdgeE };
            for (EdgeEngine::Edge e : order) {
                const bool horiz = e == EdgeEngine::EdgeN || e == EdgeEngine::EdgeS;
                const int dx = e == EdgeEngine::EdgeW ? -1 : e == EdgeEngine::EdgeE ? 1 : 0;
                const int dy = e == EdgeEngine::EdgeN ? -1 : e == EdgeEngine::EdgeS ? 1 : 0;
                if (horiz) {
                    for (int y = b.top(); y <= b.bottom(); ++y) {
                        int start = -1;
                        for (int x = b.left(); x <= b.right() + 1; ++x) {
                            const bool on = x <= b.right() && in(x, y) && !in(x + dx, y + dy);
                            if (on && start < 0) start = x;
                            if (!on && start >= 0) { engine.drawEdge(start, y, x - 1, y, e); ++runs; start = -1; }
                        }
                    }
                } else {
                    for (int x = b.left(); x <= b.right(); ++x) {
                        int start = -1;
                        for (int y = b.top(); y <= b.bottom() + 1; ++y) {
                            const bool on = y <= b.bottom() && in(x, y) && !in(x + dx, y + dy);
                            if (on && start < 0) start = y;
                            if (!on && start >= 0) { engine.drawEdge(x, start, x, y - 1, e); ++runs; start = -1; }
                        }
                    }
                }
            }
        }
        QJsonObject r = cv.summary();
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
        } else {
            cv.apply(ctx.label);
            pushNoBlend(doc, engine.noBlendRgn);
            if (!cv.bounds().isEmpty()) followEdit(doc, cv.bounds().center().x(), cv.bounds().center().y());
        }
        r.insert(L("style"), style->mLabel);
        r.insert(L("layer"), layer);
        r.insert(L("runs"), runs);
        r.insert(L("noBlend"), regionsJson(engine.noBlendRgn));
        return r;
    });

    s->addMethod(L("fence.draw"), L("Draw a Fences.txt fence along a path of grid-line vertices (alternating pieces, NorthWest corners "
                                    "like the Draw Fence tool), with posts at free ends and corners, and optional gates. One undo step."), true,
                 schemaObject(props({{"style", T("string", "Fences.txt label; default the first")},
                                     {"path", arrayOf("array", "Vertices [[x, y], ...] on tile grid lines; horizontal/vertical segments")},
                                     {"closed", T("boolean", "Join the last point to the first")},
                                     {"posts", T("boolean", "Post on vertices whose tile is still free. Default true")},
                                     {"gates", arrayOf("array", "Tile cells [[x, y], ...] on the fence that become gates")},
                                     {"gateLayer", T("string", "Layer for the gate door when the style has a gate-space piece; default <level>_Walls2")},
                                     {"layer", T("string", "Default: style layer, else 0_Walls")}}), req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QVector<QPoint> path = intPath(p, "path", 2);
        if (boolParam(p, "closed", false) && path.first() != path.last())
            path << path.first();
        checkAxisPath(path, "path");
        for (const QPoint &c : path)
            if (c.x() < 0 || c.y() < 0 || c.x() > doc->map()->width() || c.y() > doc->map()->height())
                throw Error(OutOfBounds, QStringLiteral("Path point %1,%2 is outside the map").arg(c.x()).arg(c.y()));
        Owned<Fence> owned;
        readStyles<Fence, FenceFile>(QStringLiteral("Fences.txt"), owned, &FenceFile::read, &FenceFile::takeFences);
        Fence *style = findStyle(owned.list, stringParam(p, "style", QString()), "Fences.txt");
        const QString layer = defaultLayer(doc->map(), style->mLayer, stringParam(p, "layer", QString()),
                                           QStringList() << QStringLiteral("0_Walls"));
        int level = 0;
        MapLevel::levelForLayer(layer, &level);
        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        const QVector<Tile*> tiles = resolveStyleTiles(res, style->mTileNames, nullptr);
        FenceEngine engine(&cv, layer, tiles);
        for (int i = 0; i + 1 < path.size(); ++i) {
            const QPoint a = path.at(i), b = path.at(i + 1);
            if (a.y() == b.y()) {
                if (b.x() > a.x()) engine.drawNorthEdge(a.x(), a.y(), b.x() - 1);
                else engine.drawNorthEdge(a.x() - 1, a.y(), b.x());
            } else {
                if (b.y() > a.y()) engine.drawWestEdge(a.x(), a.y(), b.y() - 1);
                else engine.drawWestEdge(a.x(), a.y() - 1, b.y());
            }
        }
        int posts = 0;
        if (boolParam(p, "posts", true) && tiles[Fence::Post]) {
            QSet<quint64> done;
            for (const QPoint &v : path) {
                if (done.contains(cellKey(v.x(), v.y())) || !cv.contains(v.x(), v.y()))
                    continue;
                done.insert(cellKey(v.x(), v.y()));
                if (cv.at(cv.key(layer), v.x(), v.y()))
                    continue;
                cv.set(layer, v.x(), v.y(), tiles[Fence::Post]);
                ++posts;
            }
        }
        const QString gateLayer = stringParam(p, "gateLayer", levelLayer(level, "Walls2"));
        int gates = 0;
        const QJsonArray g = p.value(L("gates")).toArray();
        for (int i = 0; i < g.size(); ++i) {
            const QPoint c = intPoint(g.at(i), QStringLiteral("gates[%1]").arg(i));
            checkRect(doc, c.x(), c.y(), 1, 1);
            Tile *current = cv.at(cv.key(layer), c.x(), c.y());
            const bool west = engine.isWestPiece(current);
            if (!current || current == tiles[Fence::Post])
                throw Error(InvalidParams, QStringLiteral("gates[%1]: no fence piece at %2,%3").arg(i).arg(c.x()).arg(c.y()));
            Tile *space = engine.gateTile(c.x(), c.y(), west);
            Tile *door = tiles[west ? Fence::GateDoorW : Fence::GateDoorN];
            if (space && space != door) {
                cv.set(layer, c.x(), c.y(), space);
                if (door) cv.set(gateLayer, c.x(), c.y(), door);
            } else if (door) {
                cv.set(layer, c.x(), c.y(), door);
            }
            ++gates;
        }
        QJsonObject r = cv.summary();
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
        } else {
            cv.apply(ctx.label);
            if (!cv.bounds().isEmpty()) followEdit(doc, cv.bounds().center().x(), cv.bounds().center().y());
        }
        r.insert(L("style"), style->mLabel);
        r.insert(L("layer"), layer);
        r.insert(L("posts"), posts);
        r.insert(L("gates"), gates);
        return r;
    });

    s->addMethod(L("wall.path"), L("Walls along a path of grid-line vertices. Walls only use the West and North pieces (a wall on the south or "
                                   "east side of a cell goes on the neighbor cell), NorthWest where two meet in a cell and the SouthEast "
                                   "post where they meet at a cell corner. Joins existing walls of the same style. One undo step."), true,
                 schemaObject(props({{"path", arrayOf("array", "Vertices [[x, y], ...] on tile grid lines; horizontal/vertical segments")},
                                     {"closed", T("boolean", "Join the last point to the first")},
                                     {"style", T("string", "BuildingTiles.txt wall entry (its West tile, e.g. walls_exterior_house_01_0) or a wall tileset name")},
                                     {"tiles", T("object", "Pieces: west, north, northWest, southEast, westDoor, northDoor, westWindow, northWindow")},
                                     {"openings", arrayOf("object", "[{at: [x, y] cell, type: door|window, side?: north|west, tile?: frame piece, object?: tile on objectLayer}]")},
                                     {"objectLayer", T("string", "Layer for opening objects, default <level>_Walls2")},
                                     {"layer", T("string", "Default <level>_Walls")}, {"level", T("integer", "Default 0")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        QVector<QPoint> path = intPath(p, "path", 2);
        if (boolParam(p, "closed", false) && path.first() != path.last())
            path << path.first();
        checkAxisPath(path, "path");
        for (const QPoint &c : path)
            if (c.x() < 0 || c.y() < 0 || c.x() >= doc->map()->width() || c.y() >= doc->map()->height())
                throw Error(OutOfBounds, QStringLiteral("Path point %1,%2 is outside the map (walls need the cell at each vertex)").arg(c.x()).arg(c.y()));
        const int level = intParam(p, "level", 0);
        const QString layer = stringParam(p, "layer", levelLayer(level, "Walls"));

        QMap<QString, QString> pieces;
        const char *keys[] = { "west", "north", "northWest", "southEast", "westWindow", "northWindow", "westDoor", "northDoor" };
        const char *enums[] = { "West", "North", "NorthWest", "SouthEast", "WestWindow", "NorthWindow", "WestDoor", "NorthDoor" };
        const int fallback[] = { 0, 1, 2, 3, 8, 9, 10, 11 };
        const QString style = stringParam(p, "style", QString());
        QString styleFound;
        if (!style.isEmpty()) {
            BTMgr *mgr = BTMgr::instance();
            const QString wanted = BTMgr::normalizeTileName(style);
            QList<BuildingEditor::BuildingTileCategory*> cats;
            if (mgr->catEWalls()) cats << mgr->catEWalls();
            if (mgr->catIWalls()) cats << mgr->catIWalls();
            BuildingEditor::BuildingTileEntry *entry = nullptr;
            for (int pass = 0; pass < 2 && !entry; ++pass) {
                for (BuildingEditor::BuildingTileCategory *cat : cats) {
                    const int westEnum = cat->enumFromString(QStringLiteral("West"));
                    for (BuildingEditor::BuildingTileEntry *e : cat->entries()) {
                        BuildingEditor::BuildingTile *w = westEnum >= 0 ? e->tile(westEnum) : nullptr;
                        if (!w || w->isNone())
                            continue;
                        if ((pass == 0 && BTMgr::normalizeTileName(w->name()) == wanted)
                                || (pass == 1 && w->mTilesetName == style)) {
                            entry = e;
                            break;
                        }
                    }
                    if (entry) break;
                }
            }
            if (entry) {
                for (int i = 0; i < 8; ++i) {
                    const int e = entry->category()->enumFromString(L(enums[i]));
                    BuildingEditor::BuildingTile *t = e >= 0 ? entry->tile(e) : nullptr;
                    if (t && !t->isNone())
                        pieces.insert(L(keys[i]), t->name());
                }
                styleFound = entry->category()->name();
            } else if (!style.contains(QRegularExpression(QStringLiteral("_\\d+$")))) {
                for (int i = 0; i < 8; ++i)
                    pieces.insert(L(keys[i]), QStringLiteral("%1_%2").arg(style).arg(fallback[i]));
                styleFound = QStringLiteral("tileset");
            } else {
                throw Error(NotFound, QStringLiteral("No wall entry in BuildingTiles.txt has West tile %1").arg(style));
            }
        }
        const QJsonObject over = p.value(L("tiles")).toObject();
        for (int i = 0; i < 8; ++i)
            if (over.value(L(keys[i])).isString())
                pieces.insert(L(keys[i]), over.value(L(keys[i])).toString());
        for (const char *k : { "west", "north", "northWest", "southEast" })
            if (pieces.value(L(k)).isEmpty())
                throw Error(InvalidParams, QStringLiteral("Wall piece '%1' is missing: give style or tiles.%1").arg(L(k)));

        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        Tile *tW = res.resolve(pieces.value(L("west"))), *tN = res.resolve(pieces.value(L("north")));
        Tile *tNW = res.resolve(pieces.value(L("northWest"))), *tSE = res.resolve(pieces.value(L("southEast")));
        QHash<quint64, int> sides;
        auto existing = [&](int x, int y) {
            Tile *t = cv.at(layer, x, y);
            int m = 0;
            if (t == tN) m = 1;
            else if (t == tW) m = 2;
            else if (t == tNW) m = 3;
            return m;
        };
        QSet<quint64> touched;
        for (int i = 0; i + 1 < path.size(); ++i) {
            const QPoint a = path.at(i), b = path.at(i + 1);
            if (a.y() == b.y()) {
                for (int x = qMin(a.x(), b.x()); x < qMax(a.x(), b.x()); ++x) {
                    const quint64 k = cellKey(x, a.y());
                    if (!sides.contains(k)) sides[k] = existing(x, a.y());
                    sides[k] |= 1;
                    touched.insert(k);
                }
            } else {
                for (int y = qMin(a.y(), b.y()); y < qMax(a.y(), b.y()); ++y) {
                    const quint64 k = cellKey(a.x(), y);
                    if (!sides.contains(k)) sides[k] = existing(a.x(), y);
                    sides[k] |= 2;
                    touched.insert(k);
                }
            }
        }
        auto sideAt = [&](int x, int y) { return sides.contains(cellKey(x, y)) ? sides.value(cellKey(x, y)) : existing(x, y); };
        for (quint64 k : touched) {
            const QPoint c = keyCell(k);
            const int m = sides.value(k);
            cv.set(layer, c.x(), c.y(), m == 3 ? tNW : m == 1 ? tN : tW);
        }
        int pillars = 0;
        QSet<quint64> checked;
        for (int i = 0; i + 1 < path.size(); ++i) {
            const QPoint a = path.at(i), b = path.at(i + 1);
            const int dx = b.x() > a.x() ? 1 : b.x() < a.x() ? -1 : 0, dy = b.y() > a.y() ? 1 : b.y() < a.y() ? -1 : 0;
            for (QPoint v = a;; v += QPoint(dx, dy)) {
                const quint64 k = cellKey(v.x(), v.y());
                if (!checked.contains(k) && cv.contains(v.x(), v.y())) {
                    checked.insert(k);
                    if (sideAt(v.x(), v.y()) == 0 && (sideAt(v.x() - 1, v.y()) & 1) && (sideAt(v.x(), v.y() - 1) & 2)
                            && cv.at(layer, v.x(), v.y()) == nullptr) {
                        cv.set(layer, v.x(), v.y(), tSE);
                        ++pillars;
                    }
                }
                if (v == b) break;
            }
        }
        const QString objectLayer = stringParam(p, "objectLayer", levelLayer(level, "Walls2"));
        int openings = 0;
        const QJsonArray ops = p.value(L("openings")).toArray();
        for (int i = 0; i < ops.size(); ++i) {
            const QJsonObject o = ops.at(i).toObject();
            const QPoint c = intPoint(o.value(L("at")), QStringLiteral("openings[%1].at").arg(i));
            const int m = sideAt(c.x(), c.y());
            if (!touched.contains(cellKey(c.x(), c.y())) || m == 0)
                throw Error(InvalidParams, QStringLiteral("openings[%1]: no wall of this path at %2,%3").arg(i).arg(c.x()).arg(c.y()));
            QString side = o.value(L("side")).toString().toLower();
            if (side.isEmpty()) {
                if (m == 3)
                    throw Error(InvalidParams, QStringLiteral("openings[%1]: cell %2,%3 has both walls; give side north or west").arg(i).arg(c.x()).arg(c.y()));
                side = m == 1 ? QStringLiteral("north") : QStringLiteral("west");
            }
            if (side != QLatin1String("north") && side != QLatin1String("west"))
                throw Error(InvalidParams, QStringLiteral("openings[%1].side must be north or west").arg(i));
            const bool north = side == QLatin1String("north");
            if (!(m & (north ? 1 : 2)))
                throw Error(InvalidParams, QStringLiteral("openings[%1]: no %2 wall at %3,%4").arg(i).arg(side).arg(c.x()).arg(c.y()));
            const QString type = o.value(L("type")).toString(QStringLiteral("door")).toLower();
            if (type != QLatin1String("door") && type != QLatin1String("window"))
                throw Error(InvalidParams, QStringLiteral("openings[%1].type must be door or window").arg(i));
            QString frame = o.value(L("tile")).toString();
            if (frame.isEmpty())
                frame = pieces.value(QStringLiteral("%1%2").arg(north ? L("north") : L("west"), type == QLatin1String("door") ? L("Door") : L("Window")));
            if (frame.isEmpty())
                throw Error(InvalidParams, QStringLiteral("openings[%1]: the style has no %2 %3 piece; give tile").arg(i).arg(side, type));
            if (m == 3) {
                Tile *other = north ? tW : tN;
                cv.set(layer, c.x(), c.y(), res.resolve(frame));
                const QString otherLayer = levelLayer(level, "Walls2");
                if (otherLayer != layer) cv.set(otherLayer, c.x(), c.y(), other);
            } else {
                cv.set(layer, c.x(), c.y(), res.resolve(frame));
            }
            if (o.value(L("object")).isString())
                cv.set(objectLayer, c.x(), c.y(), res.resolve(o.value(L("object")).toString()));
            ++openings;
        }
        QJsonObject r = cv.summary();
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
        } else {
            cv.apply(ctx.label);
            if (!cv.bounds().isEmpty()) followEdit(doc, cv.bounds().center().x(), cv.bounds().center().y());
        }
        r.insert(L("layer"), layer);
        r.insert(L("walls"), touched.size());
        r.insert(L("pillars"), pillars);
        r.insert(L("openings"), openings);
        if (!styleFound.isEmpty()) r.insert(L("styleFrom"), styleFound);
        QJsonObject used;
        for (auto it = pieces.begin(); it != pieces.end(); ++it) used.insert(it.key(), it.value());
        r.insert(L("pieces"), used);
        return r;
    });

    s->addMethod(L("tile.line"), L("Tiles along a straight line between two cells (Bresenham). tiles are picked with a fixed seed. One undo step."), true,
                 schemaObject(props({{"layer", T("string")}, {"tile", T("string")}, {"tiles", arrayOf("string", "Pick one per cell")},
                                     {"from", T("array", "[x, y]")}, {"to", T("array", "[x, y]")}, {"seed", T("integer")}}),
                              req({"layer", "from", "to"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QPoint a = intPoint(p.value(L("from")), QStringLiteral("from")), b = intPoint(p.value(L("to")), QStringLiteral("to"));
        checkRect(doc, a.x(), a.y(), 1, 1);
        checkRect(doc, b.x(), b.y(), 1, 1);
        const QStringList tiles = tileListParam(p);
        if (tiles.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Give tile or tiles"));
        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        const QString layer = stringParam(p, "layer");
        const quint32 seed = quint32(intParam(p, "seed", 1));
        const QVector<QPoint> cells = bresenham(a, b);
        for (const QPoint &c : cells)
            cv.set(layer, c.x(), c.y(), res.resolve(pickTile(tiles, seed, c.x(), c.y())));
        QJsonObject r = cv.summary();
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        else { cv.apply(ctx.label); followEdit(doc, (a.x() + b.x()) / 2, (a.y() + b.y()) / 2); }
        r.insert(L("cells"), pointsJson(cells, 256));
        return r;
    });

    s->addMethod(L("tile.polygon"), L("Tiles on a polygon given by tile cells: outline (Bresenham) and, with fill (default), every cell inside; "
                                      "fill and outline use the same cells. One undo step."), true,
                 schemaObject(props({{"layer", T("string")}, {"tile", T("string")}, {"tiles", arrayOf("string", "Pick one per cell")},
                                     {"points", arrayOf("array", "Vertices [[x, y], ...] (cells)")},
                                     {"fill", T("boolean", "Default true")}, {"seed", T("integer")}}),
                              req({"layer", "points"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QVector<QPoint> pts = intPath(p, "points", 2);
        const QVector<QPoint> cells = rasterCellPolygon(pts, boolParam(p, "fill", true));
        checkRegion(doc, cellsRegion(cells));
        const QStringList tiles = tileListParam(p);
        if (tiles.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Give tile or tiles"));
        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        const QString layer = stringParam(p, "layer");
        const quint32 seed = quint32(intParam(p, "seed", 1));
        for (const QPoint &c : cells)
            cv.set(layer, c.x(), c.y(), res.resolve(pickTile(tiles, seed, c.x(), c.y())));
        QJsonObject r = cv.summary();
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        else { cv.apply(ctx.label); followEdit(doc, cv.bounds().center().x(), cv.bounds().center().y()); }
        r.insert(L("cellCount"), cells.size());
        return r;
    });

    const QJsonObject roadCommon = props({
        {"width", T("integer", "Asphalt width, default 6")},
        {"sidewalk", T("integer", "Sidewalk width on each side, default 2; 0 for none")},
        {"tiles", arrayOf("string", "Asphalt tiles (default those of road.build)")},
        {"sidewalkTile", T("string", "Default floors_exterior_tilesandstone_01_0")},
        {"curb", T("string", "Curbs.txt style, true (first style) or false. Default true when there is a sidewalk")},
        {"curbLayer", T("string", "Default: style layer, else 0_Curbs, else 0_FloorOverlay")},
        {"curbSwap", T("boolean", "Swap the far/near piece sets")},
        {"suppressBlend", T("boolean", "Curb option: erase blend tiles under it and set NoBlend")},
        {"lines", T("string", "Center lines: Roads.txt lines name, true (first), or {innerNS, innerWE, outerNS, outerWE}")},
        {"linesLayer", T("string", "Default <level>_FloorOverlay")},
        {"level", T("integer", "Default 0")}, {"seed", T("integer")}});

    s->addMethod(L("road.profile"), L("A whole road in one command along a path of center-line vertices (horizontal, vertical or 45 degree segments): "
                                      "sidewalks, asphalt (road.build), curbs around the asphalt with corner joins, and center lines that stop at turns. "
                                      "Diagonal segments get asphalt and sidewalk only. One undo step."), true,
                 schemaObject(merged(roadCommon, props({{"path", arrayOf("array", "Center-line vertices [[x, y], ...]")}})), req({"path"})),
                 [s](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QVector<QPoint> path = intPath(p, "path", 2);
        const int W = intParam(p, "width", 6), sw = intParam(p, "sidewalk", 2);
        if (W < 1 || sw < 0)
            throw Error(InvalidParams, QStringLiteral("width must be >= 1 and sidewalk >= 0"));
        const int h1 = W / 2;
        const int n = path.size() - 1;
        RoadJob job;
        QHash<quint64, QString> diagFloor;
        bool anyDiag = false;
        QSet<quint64> diagAsphalt, diagWalk;
        for (int i = 0; i < n; ++i) {
            const QPoint A = path.at(i), B = path.at(i + 1);
            const int dx = B.x() - A.x(), dy = B.y() - A.y();
            if (dx == 0 && dy == 0)
                throw Error(InvalidParams, QStringLiteral("path points %1 and %2 are the same").arg(i).arg(i + 1));
            const bool jointA = i > 0, jointB = i < n - 1;
            if (dx != 0 && dy != 0) {
                if (qAbs(dx) != qAbs(dy))
                    throw Error(InvalidParams, QStringLiteral("path segment %1 must be horizontal, vertical or 45 degrees").arg(i));
                anyDiag = true;
                const QPointF d = QPointF(dx, dy) / qSqrt(qreal(dx * dx + dy * dy));
                const QPointF nrm(-d.y(), d.x());
                auto band = [&](qreal half, qreal extend) {
                    const QPointF a = QPointF(A) - d * extend, b = QPointF(B) + d * extend;
                    QPolygonF poly;
                    poly << a + nrm * half << b + nrm * half << b - nrm * half << a - nrm * half;
                    return scanPolygon(poly, 0.5);
                };
                for (const QPoint &c : band(W / 2.0 + sw, sw > 0 ? 0.5 : 0))
                    diagWalk.insert(cellKey(c.x(), c.y()));
                for (const QPoint &c : band(W / 2.0, 0.5))
                    diagAsphalt.insert(cellKey(c.x(), c.y()));
                continue;
            }
            if (dy == 0) {
                const int top = A.y() - h1;
                int lo = qMin(A.x(), B.x()), hi = qMax(A.x(), B.x());
                int wlo = lo, whi = hi;
                for (int k = 0; k < 2; ++k) {
                    const QPoint V = k ? B : A;
                    if (!(k ? jointB : jointA)) continue;
                    lo = qMin(lo, V.x() - h1); hi = qMax(hi, V.x() - h1 + W);
                    wlo = qMin(wlo, V.x() - h1 - sw); whi = qMax(whi, V.x() - h1 + W + sw);
                }
                job.asphalt << QRect(lo, top, hi - lo, W);
                job.sidewalk << QRect(wlo, top - sw, whi - wlo, W + 2 * sw);
                if (!jointA) addEndCap(job, true, A.x(), top, top + W, dx > 0);
                if (!jointB) addEndCap(job, true, B.x(), top, top + W, dx < 0);
                int from = qMin(A.x(), B.x()), to = qMax(A.x(), B.x());
                for (int k = 0; k < 2; ++k) {
                    const QPoint V = k ? B : A;
                    if (!(k ? jointB : jointA)) continue;
                    if (V.x() == from) from = V.x() - h1 + W;
                    else to = V.x() - h1;
                }
                if (from < to) job.lines.append({true, A.y(), from, to});
            } else {
                const int left = A.x() - h1;
                int lo = qMin(A.y(), B.y()), hi = qMax(A.y(), B.y());
                int wlo = lo, whi = hi;
                for (int k = 0; k < 2; ++k) {
                    const QPoint V = k ? B : A;
                    if (!(k ? jointB : jointA)) continue;
                    lo = qMin(lo, V.y() - h1); hi = qMax(hi, V.y() - h1 + W);
                    wlo = qMin(wlo, V.y() - h1 - sw); whi = qMax(whi, V.y() - h1 + W + sw);
                }
                job.asphalt << QRect(left, lo, W, hi - lo);
                job.sidewalk << QRect(left - sw, wlo, W + 2 * sw, whi - wlo);
                if (!jointA) addEndCap(job, false, A.y(), left, left + W, dy > 0);
                if (!jointB) addEndCap(job, false, B.y(), left, left + W, dy < 0);
                int from = qMin(A.y(), B.y()), to = qMax(A.y(), B.y());
                for (int k = 0; k < 2; ++k) {
                    const QPoint V = k ? B : A;
                    if (!(k ? jointB : jointA)) continue;
                    if (V.y() == from) from = V.y() - h1 + W;
                    else to = V.y() - h1;
                }
                if (from < to) job.lines.append({false, A.x(), from, to});
            }
        }
        if (anyDiag) {
            QSet<quint64> axisAsphalt;
            for (const QRect &r : job.asphalt)
                for (int y = r.top(); y <= r.bottom(); ++y)
                    for (int x = r.left(); x <= r.right(); ++x)
                        axisAsphalt.insert(cellKey(x, y));
            QStringList tiles;
            for (const QJsonValue &v : p.value(L("tiles")).toArray()) tiles << v.toString();
            if (tiles.isEmpty()) tiles << QStringLiteral("floors_exterior_street_01_16") << QStringLiteral("floors_exterior_street_01_17");
            const QString walk = stringParam(p, "sidewalkTile", QStringLiteral("floors_exterior_tilesandstone_01_0"));
            const quint32 seed = quint32(intParam(p, "seed", 1));
            if (sw > 0)
                for (quint64 k : diagWalk)
                    if (!axisAsphalt.contains(k) && !diagAsphalt.contains(k))
                        diagFloor.insert(k, walk);
            for (quint64 k : diagAsphalt) {
                const QPoint c = keyCell(k);
                diagFloor.insert(k, pickTile(tiles, seed, c.x(), c.y()));
            }
        }
        QJsonObject r = buildRoad(s, doc, p, ctx, job, W, sw, diagFloor, !anyDiag).toObject();
        r.insert(L("segments"), n);
        if (anyDiag) r.insert(L("diagonalTiles"), diagFloor.size());
        return r;
    });

    s->addMethod(L("road.intersection"), L("A road crossing in one command: X (4 arms), T (3 arms) or L (2 arms) around the center vertex 'at', "
                                           "with sidewalks, curbs around the corners and center lines cut at the crossing. One undo step."), true,
                 schemaObject(merged(roadCommon, props({{"at", T("array", "Center vertex [x, y]")},
                                                        {"type", T("string", "X, T or L (default X)")},
                                                        {"stem", T("string", "T: direction of the stem n|s|e|w (default s)")},
                                                        {"arms", arrayOf("string", "Explicit arms, e.g. [\"n\", \"e\"]; overrides type")},
                                                        {"armLength", T("integer", "Arm length from the crossing, default width + 2")}})),
                              req({"at"})),
                 [s](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QPoint at = intPoint(p.value(L("at")), QStringLiteral("at"));
        const int W = intParam(p, "width", 6), sw = intParam(p, "sidewalk", 2);
        if (W < 1 || sw < 0)
            throw Error(InvalidParams, QStringLiteral("width must be >= 1 and sidewalk >= 0"));
        const int len = intParam(p, "armLength", W + 2);
        if (len < 1)
            throw Error(InvalidParams, QStringLiteral("armLength must be >= 1"));
        QStringList arms;
        for (const QJsonValue &v : p.value(L("arms")).toArray()) arms << v.toString().toLower();
        const QString type = stringParam(p, "type", QStringLiteral("X")).toUpper();
        if (arms.isEmpty()) {
            if (type == QLatin1String("X")) arms = QStringList{QStringLiteral("n"), QStringLiteral("e"), QStringLiteral("s"), QStringLiteral("w")};
            else if (type == QLatin1String("T")) {
                const QString stem = stringParam(p, "stem", QStringLiteral("s")).toLower();
                if (stem == QLatin1String("n") || stem == QLatin1String("s")) arms = QStringList{QStringLiteral("e"), QStringLiteral("w"), stem};
                else if (stem == QLatin1String("e") || stem == QLatin1String("w")) arms = QStringList{QStringLiteral("n"), QStringLiteral("s"), stem};
                else throw Error(InvalidParams, QStringLiteral("stem must be n, s, e or w"));
            } else if (type == QLatin1String("L")) arms = QStringList{QStringLiteral("e"), QStringLiteral("s")};
            else throw Error(InvalidParams, QStringLiteral("type must be X, T or L"));
        }
        arms.removeDuplicates();
        for (const QString &a : arms)
            if (a != QLatin1String("n") && a != QLatin1String("s") && a != QLatin1String("e") && a != QLatin1String("w"))
                throw Error(InvalidParams, QStringLiteral("arms must be n, s, e or w"));
        if (arms.size() < 2)
            throw Error(InvalidParams, QStringLiteral("An intersection needs at least 2 arms"));
        const int h1 = W / 2;
        const int jx = at.x() - h1, jy = at.y() - h1;
        RoadJob job;
        job.asphalt << QRect(jx, jy, W, W);
        job.sidewalk << QRect(jx - sw, jy - sw, W + 2 * sw, W + 2 * sw);
        for (const QString &a : arms) {
            if (a == QLatin1String("n")) {
                job.asphalt << QRect(jx, jy - len, W, len);
                job.sidewalk << QRect(jx - sw, jy - len, W + 2 * sw, len);
                addEndCap(job, false, jy - len, jx, jx + W, true);
                job.lines.append({false, at.x(), jy - len, jy});
            } else if (a == QLatin1String("s")) {
                job.asphalt << QRect(jx, jy + W, W, len);
                job.sidewalk << QRect(jx - sw, jy + W, W + 2 * sw, len);
                addEndCap(job, false, jy + W + len, jx, jx + W, false);
                job.lines.append({false, at.x(), jy + W, jy + W + len});
            } else if (a == QLatin1String("w")) {
                job.asphalt << QRect(jx - len, jy, len, W);
                job.sidewalk << QRect(jx - len, jy - sw, len, W + 2 * sw);
                addEndCap(job, true, jx - len, jy, jy + W, true);
                job.lines.append({true, at.y(), jx - len, jx});
            } else {
                job.asphalt << QRect(jx + W, jy, len, W);
                job.sidewalk << QRect(jx + W, jy - sw, len, W + 2 * sw);
                addEndCap(job, true, jx + W + len, jy, jy + W, false);
                job.lines.append({true, at.y(), jx + W, jx + W + len});
            }
        }
        QJsonObject r = buildRoad(s, doc, p, ctx, job, W, sw).toObject();
        r.insert(L("arms"), QJsonArray::fromStringList(arms));
        r.insert(L("crossing"), rectJson(QRect(jx, jy, W, W)));
        return r;
    });

    s->addMethod(L("road.decay"), L("Wear on asphalt: potholes, cracks and stains from the rules (labels with Pothole, Crack, Stain/Oil) at a seeded "
                                    "density. mode bmp (default) paints the BMP so the blender adds the blends; mode tiles puts the tiles in an overlay layer. "
                                    "Only cells on asphalt are used. One undo step."), true,
                 schemaObject(merged(region, props({{"density", T("number", "Share of asphalt cells that start a defect, 0..1, default 0.04")},
                                                    {"seed", T("integer")},
                                                    {"kinds", arrayOf("string", "potholes, cracks, stains (default potholes and cracks)")},
                                                    {"mode", T("string", "bmp (default) or tiles")},
                                                    {"layer", T("string", "tiles mode: overlay layer, default 0_FloorOverlay")},
                                                    {"stainTiles", arrayOf("string", "Tiles for stains when the rules have none")},
                                                    {"onlyOn", arrayOf("string", "Floor tile names or prefixes that count as asphalt")}}))),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        MapDocument *doc = requireDoc();
        const QRegion rgn = requireRegion(doc, p);
        const double density = p.value(L("density")).toDouble(0.04);
        if (density < 0 || density > 1)
            throw Error(InvalidParams, QStringLiteral("density must be 0..1"));
        const QString mode = stringParam(p, "mode", QStringLiteral("bmp")).toLower();
        if (mode != QLatin1String("bmp") && mode != QLatin1String("tiles"))
            throw Error(InvalidParams, QStringLiteral("mode must be bmp or tiles"));
        QStringList kinds;
        for (const QJsonValue &v : p.value(L("kinds")).toArray()) kinds << v.toString().toLower();
        if (kinds.isEmpty()) kinds << QStringLiteral("potholes") << QStringLiteral("cracks");
        BmpRulesView rules;
        loadBmpRules(doc, rules, !ctx.dryRun && mode == QLatin1String("bmp"));

        struct Kind { QString name; QList<BmpRule*> rules; QStringList tiles; int maxSize; };
        QVector<Kind> list;
        for (const QString &k : kinds) {
            Kind kind;
            kind.name = k;
            QStringList keys;
            if (k == QLatin1String("potholes")) { keys << QStringLiteral("pothole"); kind.maxSize = 3; }
            else if (k == QLatin1String("cracks")) { keys << QStringLiteral("crack"); kind.maxSize = 2; }
            else if (k == QLatin1String("stains")) { keys << QStringLiteral("stain") << QStringLiteral("oil"); kind.maxSize = 1; }
            else throw Error(InvalidParams, QStringLiteral("Unknown kind '%1' (potholes, cracks, stains)").arg(k));
            for (BmpRule *rule : rules.rules) {
                if (rule->obsolete) continue;
                const QString n = normalized(rule->label);
                for (const QString &key : keys)
                    if (n.contains(key)) { kind.rules << rule; kind.tiles += rules.ruleTiles(rule); break; }
            }
            if (k == QLatin1String("stains"))
                for (const QJsonValue &v : p.value(L("stainTiles")).toArray()) kind.tiles << v.toString();
            if (kind.tiles.isEmpty() && kind.rules.isEmpty())
                throw Error(NotFound, QStringLiteral("No rule for %1 in %2%3").arg(k, rules.source,
                            k == QLatin1String("stains") ? QStringLiteral("; pass stainTiles") : QString()));
            if (mode == QLatin1String("bmp") && kind.rules.isEmpty())
                throw Error(InvalidParams, QStringLiteral("%1 has no BMP rule; use mode tiles").arg(k));
            if (mode == QLatin1String("tiles") && kind.tiles.isEmpty())
                throw Error(NotFound, QStringLiteral("%1 has no tiles").arg(k));
            list << kind;
        }

        QStringList asphaltPrefixes;
        for (const QJsonValue &v : p.value(L("onlyOn")).toArray()) asphaltPrefixes << v.toString();
        QSet<QRgb> asphaltColors;
        if (asphaltPrefixes.isEmpty()) {
            asphaltPrefixes << QStringLiteral("floors_exterior_street");
            for (BmpRule *rule : rules.rules) {
                const QString n = normalized(rule->label);
                if (rule->bitmapIndex == 0 && (n.contains(QLatin1String("asphalt")) || n.contains(QLatin1String("street")) || n.contains(QLatin1String("road")))) {
                    asphaltColors.insert(rule->color);
                    asphaltPrefixes += rules.ruleTiles(rule);
                }
            }
        }
        TileLayer *floor = findTileLayer(doc->map(), QStringLiteral("0_Floor"));
        const QImage &bmp0 = doc->map()->rbmp(0).rimage();
        auto isAsphalt = [&](int x, int y) {
            if (asphaltColors.contains(bmp0.pixel(x, y)))
                return true;
            if (!floor || !floor->contains(x, y)) return false;
            Tile *t = floor->cellAt(x, y).tile;
            if (!t) return false;
            const QString name = BTMgr::nameForTile(t);
            for (const QString &pre : asphaltPrefixes)
                if (name == pre || name.startsWith(pre)) return true;
            return false;
        };
        QVector<QPoint> road;
        for (const QRect &r : rgn)
            for (int y = r.top(); y <= r.bottom(); ++y)
                for (int x = r.left(); x <= r.right(); ++x)
                    if (isAsphalt(x, y)) road << QPoint(x, y);
        QSet<quint64> roadSet;
        for (const QPoint &c : road) roadSet.insert(cellKey(c.x(), c.y()));

        QRandomGenerator rng(quint32(intParam(p, "seed", 1)));
        QSet<quint64> used;
        QMap<QPair<int, QRgb>, QVector<QPoint>> pixels;
        TileResolver res(doc->map());
        Canvas cv(doc, &res);
        const QString layer = stringParam(p, "layer", QStringLiteral("0_FloorOverlay"));
        QJsonObject counts;
        QHash<QString, int> perKind;
        for (const QPoint &c : road) {
            if (rng.generateDouble() >= density || used.contains(cellKey(c.x(), c.y())))
                continue;
            const Kind &kind = list.at(int(rng.bounded(quint32(list.size()))));
            BmpRule *rule = kind.rules.isEmpty() ? nullptr : kind.rules.at(int(rng.bounded(quint32(kind.rules.size()))));
            const int size = 1 + int(rng.bounded(quint32(kind.maxSize)));
            QPoint cur = c;
            for (int i = 0; i < size; ++i) {
                const quint64 k = cellKey(cur.x(), cur.y());
                if (roadSet.contains(k) && !used.contains(k)) {
                    used.insert(k);
                    if (mode == QLatin1String("bmp"))
                        pixels[qMakePair(rule->bitmapIndex, rule->color)] << cur;
                    else
                        cv.set(layer, cur.x(), cur.y(), res.resolve(kind.tiles.at(int(rng.bounded(quint32(kind.tiles.size()))))));
                    ++perKind[kind.name];
                }
                static const QPoint steps[4] = { QPoint(1, 0), QPoint(-1, 0), QPoint(0, 1), QPoint(0, -1) };
                cur += steps[rng.bounded(4u)];
            }
        }
        int painted = 0;
        for (auto it = pixels.begin(); it != pixels.end(); ++it)
            painted += paintBmp(doc, it.key().first, cellsRegion(it.value()), it.key().second, !ctx.dryRun);
        QJsonObject r;
        if (mode == QLatin1String("tiles")) {
            r = cv.summary();
            if (!ctx.dryRun) cv.apply(ctx.label);
        } else {
            r.insert(L("pixels"), painted);
        }
        if (ctx.dryRun) r.insert(L("dryRun"), true);
        for (auto it = perKind.begin(); it != perKind.end(); ++it) counts.insert(it.key(), it.value());
        r.insert(L("mode"), mode);
        r.insert(L("asphaltCells"), road.size());
        r.insert(L("defects"), counts);
        addRulesInfo(r, rules);
        if (!ctx.dryRun) followEdit(doc, rgn.boundingRect().center().x(), rgn.boundingRect().center().y());
        return r;
    });
}

} // namespace

namespace Tiled {
namespace Internal {

void registerGroundMethods(PzBridge::Server *s)
{
    registerAll(s);
}

} // namespace Internal
} // namespace Tiled
