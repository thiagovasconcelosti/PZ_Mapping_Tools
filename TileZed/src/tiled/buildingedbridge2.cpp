#include "buildingedbridge2.h"

#include "pzbridgeserver.h"

#include "BuildingEditor/basementexporter.h"
#include "BuildingEditor/building.h"
#include "BuildingEditor/buildingdocument.h"
#include "BuildingEditor/buildingdocumentmgr.h"
#include "BuildingEditor/buildingeditorwindow.h"
#include "BuildingEditor/buildingfloor.h"
#include "BuildingEditor/buildingisoview.h"
#include "BuildingEditor/buildingmap.h"
#include "BuildingEditor/buildingobjects.h"
#include "BuildingEditor/buildingorthoview.h"
#include "BuildingEditor/buildingpreferences.h"
#include "BuildingEditor/buildingroomdef.h"
#include "BuildingEditor/buildingtemplates.h"
#include "BuildingEditor/buildingtiles.h"
#include "BuildingEditor/buildingtmx.h"
#include "BuildingEditor/buildingtransform.h"
#include "BuildingEditor/buildingundoredo.h"
#include "BuildingEditor/buildingwriter.h"
#include "BuildingEditor/furnituregroups.h"

#include "tilemetainfomgr.h"
#include "zoomable.h"
#include "tileset.h"

#include <QApplication>
#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QGraphicsView>
#include <QJsonArray>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QUndoStack>

#include <memory>

using namespace BuildingEditor;
using namespace PzBridge;

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

BuildingDocument *requireDoc()
{
    BuildingDocument *doc = BuildingDocumentMgr::instance()->currentDocument();
    if (!doc)
        throw Error(NoDocument, QStringLiteral("No building is open in BuildingEd"));
    return doc;
}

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

QJsonObject ok()
{
    QJsonObject r;
    r.insert(L("ok"), true);
    return r;
}

QJsonObject dryRunResult(const QString &what, const QJsonObject &extra = QJsonObject())
{
    QJsonObject r = extra;
    r.insert(L("dryRun"), true);
    r.insert(L("would"), what);
    return r;
}

template <typename F>
void runWithoutDialogs(F f, QString *closedTitle)
{
    QTimer guard;
    guard.setInterval(50);
    QObject::connect(&guard, &QTimer::timeout, [closedTitle]() {
        if (QWidget *modal = QApplication::activeModalWidget()) {
            if (closedTitle)
                *closedTitle = modal->windowTitle();
            modal->close();
        }
    });
    guard.start();
    f();
    guard.stop();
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

BuildingFloor *floorParam(BuildingDocument *doc, const QJsonObject &p, const char *key = "level")
{
    Building *b = doc->building();
    if (!p.contains(L(key)))
        return doc->currentFloor();
    const int level = intParam(p, key);
    if (level < 0 || level >= b->floorCount())
        throw Error(OutOfBounds, QStringLiteral("Level %1 does not exist (floors: %2)").arg(level).arg(b->floorCount()));
    return b->floor(level);
}

Room *roomParam(BuildingDocument *doc, const QJsonObject &p, const char *key = "room")
{
    Building *b = doc->building();
    const QJsonValue v = p.value(L(key));
    if (v.isDouble()) {
        const int i = v.toInt();
        if (i < 0 || i >= b->roomCount())
            throw Error(NotFound, QStringLiteral("Room index %1 does not exist").arg(i));
        return b->room(i);
    }
    const QString name = v.toString();
    if (name.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Missing parameter '%1'").arg(L(key)));
    for (Room *r : b->rooms())
        if (r->internalName == name || r->Name == name)
            return r;
    throw Error(NotFound, QStringLiteral("Room '%1' does not exist").arg(name));
}

QString entryName(BuildingTileEntry *e)
{
    if (!e || e->isNone())
        return QString();
    BuildingTile *t = e->displayTile();
    return t ? t->name() : QString();
}

BuildingTileEntry *entryParam(BuildingTileCategory *cat, const QString &tileName)
{
    if (!cat)
        throw Error(InternalError, QStringLiteral("Missing tile category"));
    if (tileName.isEmpty())
        return cat->noneTileEntry();
    if (tileName.startsWith(QLatin1Char('#'))) {
        bool okNum = false;
        const int i = tileName.mid(1).toInt(&okNum);
        if (!okNum || i < 0 || i >= cat->entryCount())
            throw Error(NotFound, QStringLiteral("No entry %1 in %2").arg(tileName, cat->name()));
        return cat->entry(i);
    }
    for (BuildingTileEntry *e : cat->entries())
        if (entryName(e) == tileName)
            return e;
    throw Error(NotFound, QStringLiteral("No entry '%1' in category %2 (see tiles.list)").arg(tileName, cat->name()));
}

QJsonObject roomInfo(Building *b, Room *r)
{
    QJsonObject o;
    o.insert(L("index"), b->indexOf(r));
    o.insert(L("name"), r->Name);
    o.insert(L("internalName"), r->internalName);
    o.insert(L("color"), QColor(r->Color).name());
    QJsonObject tiles;
    for (int i = 0; i < Room::TileCount; ++i)
        tiles.insert(Room::enumToString(i), entryName(r->tile(i)));
    o.insert(L("tiles"), tiles);
    return o;
}

QString objectType(BuildingObject *o)
{
    if (o->asDoor()) return L("door");
    if (o->asWindow()) return L("window");
    if (o->asStairs()) return L("stairs");
    if (o->asFurniture()) return L("furniture");
    if (o->asRoof()) return L("roof");
    if (o->asWall()) return L("wall");
    return L("object");
}

QJsonObject roofInfo(BuildingFloor *floor, RoofObject *roof)
{
    QJsonObject j;
    j.insert(L("index"), floor->indexOf(roof));
    j.insert(L("type"), L("roof"));
    j.insert(L("roofType"), roof->typeToString());
    j.insert(L("x"), roof->x());
    j.insert(L("y"), roof->y());
    j.insert(L("w"), roof->width());
    j.insert(L("h"), roof->height());
    j.insert(L("depth"), roof->depth() == RoofObject::InvalidDepth ? QJsonValue() : QJsonValue(int(roof->depth()) / 2.0));
    j.insert(L("halfDepth"), roof->isHalfDepth());
    j.insert(L("cappedW"), roof->isCappedW());
    j.insert(L("cappedN"), roof->isCappedN());
    j.insert(L("cappedE"), roof->isCappedE());
    j.insert(L("cappedS"), roof->isCappedS());
    j.insert(L("capTiles"), entryName(roof->capTiles()));
    j.insert(L("slopeTiles"), entryName(roof->slopeTiles()));
    j.insert(L("topTiles"), entryName(roof->topTiles()));
    j.insert(L("level"), floor->level());
    j.insert(L("valid"), roof->isValidPos());
    return j;
}

bool hasRect(const QJsonObject &p)
{
    return p.contains(L("x")) && p.contains(L("y")) && p.contains(L("w")) && p.contains(L("h"));
}

QRect rectParam(const QJsonObject &p)
{
    const QRect r(intParam(p, "x"), intParam(p, "y"), intParam(p, "w"), intParam(p, "h"));
    if (r.width() < 1 || r.height() < 1)
        throw Error(InvalidParams, QStringLiteral("w and h must be >= 1"));
    return r;
}

QRegion areaParam(BuildingDocument *doc, const QJsonObject &p)
{
    QRegion area;
    if (hasRect(p))
        area = QRegion(rectParam(p));
    else
        area = doc->roomSelection();
    if (area.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Pass x, y, w, h (the room selection is empty)"));
    if (!doc->building()->bounds().contains(area.boundingRect()))
        throw Error(OutOfBounds, QStringLiteral("Area outside the building (%1x%2)")
                    .arg(doc->building()->width()).arg(doc->building()->height()));
    return area;
}

QList<BuildingFloor*> floorsParam(BuildingDocument *doc, const QJsonObject &p)
{
    if (boolParam(p, "allLevels", false))
        return doc->building()->floors();
    return QList<BuildingFloor*>() << floorParam(doc, p);
}

QString layerParam(BuildingFloor *floor, const QString &name)
{
    const QStringList names = BuildingMap::layerNames(floor->level());
    for (const QString &n : names)
        if (n.compare(name, Qt::CaseInsensitive) == 0)
            return n;
    throw Error(InvalidParams, QStringLiteral("Unknown layer '%1' on level %2. Layers: %3")
                .arg(name).arg(floor->level()).arg(names.join(L(", "))));
}

QString tileNameParam(const QString &raw)
{
    const QString name = raw.trimmed();
    QString error;
    if (!BuildingTilesMgr::validateTileName(name, &error))
        throw Error(InvalidParams, error);
    QString tilesetName;
    int index = 0;
    BuildingTilesMgr::parseTileName(name, tilesetName, index);
    if (Tiled::Tileset *ts = Tiled::Internal::TileMetaInfoMgr::instance()->tileset(tilesetName)) {
        if (!ts->isLoaded())
            Tiled::Internal::TileMetaInfoMgr::instance()->loadTilesets(QList<Tiled::Tileset*>() << ts);
    }
    return BuildingTilesMgr::normalizeTileName(name);
}

int countChanges(BuildingFloor *floor, const QString &layer, const QRegion &rgn, const QString &tile)
{
    int n = 0;
    for (const QRect &r : rgn)
        for (int x = r.left(); x <= r.right(); ++x)
            for (int y = r.top(); y <= r.bottom(); ++y)
                if (floor->grimeAt(layer, x, y) != tile)
                    ++n;
    return n;
}

bool paintRegion(BuildingDocument *doc, BuildingFloor *floor, const QString &layer,
                 const QRegion &rgn, const QString &tile, const char *undoText)
{
    if (rgn.isEmpty())
        return false;
    const QRect r = rgn.boundingRect();
    FloorTileGrid *tiles = floor->grimeAt(layer, r);
    if (!tiles->replace(rgn.translated(-r.topLeft()), tile)) {
        delete tiles;
        return false;
    }
    doc->undoStack()->push(new PaintFloorTiles(doc, floor, layer, rgn, r.topLeft(), tiles, undoText));
    return true;
}

int buildingSlot(Building *b, const QString &slot)
{
    for (int i = 0; i < Building::TileCount; ++i)
        if (b->enumToString(i).compare(slot, Qt::CaseInsensitive) == 0)
            return i;
    throw Error(InvalidParams, QStringLiteral("Unknown building slot '%1'").arg(slot));
}

int roomSlot(const QString &slot)
{
    for (int i = 0; i < Room::TileCount; ++i)
        if (Room::enumToString(i).compare(slot, Qt::CaseInsensitive) == 0)
            return i;
    throw Error(InvalidParams, QStringLiteral("Unknown room slot '%1'").arg(slot));
}

BuildingTileEntry *buildingSlotEntry(Building *b, int slot, const QString &tile)
{
    return entryParam(BuildingTilesMgr::instance()->category(b->categoryEnum(slot)), tile);
}

void pushBuildingTile(BuildingDocument *doc, int e, BuildingTileEntry *entry)
{
    Building *b = doc->building();
    if (b->tile(e) == entry)
        return;
    QUndoStack *undoStack = doc->undoStack();
    undoStack->push(new ChangeBuildingTile(doc, e, entry, false));
    if (e == Building::RoofCap || e == Building::RoofSlope) {
        const int which = (e == Building::RoofCap) ? RoofObject::TileCap : RoofObject::TileSlope;
        for (BuildingObject *object : b->objects()) {
            if (RoofObject *roof = object->asRoof()) {
                if (roof->tile(which) != entry)
                    undoStack->push(new ChangeObjectTile(doc, roof, entry, false, which));
            }
        }
    }
}

QJsonObject buildingTilesJson(Building *b)
{
    QJsonObject tiles;
    for (int i = 0; i < Building::TileCount; ++i)
        tiles.insert(b->enumToString(i), entryName(b->tile(i)));
    return tiles;
}

QJsonObject keyValuesJson(const Tiled::Properties &properties)
{
    QJsonObject o;
    for (auto it = properties.constBegin(); it != properties.constEnd(); ++it)
        o.insert(it.key(), it.value());
    return o;
}

QJsonValue basementJson(Building *b)
{
    if (!b->hasBasementAccess())
        return QJsonValue();
    const BasementAccess ba = b->basementAccess();
    QJsonObject o;
    o.insert(L("x"), ba.mX);
    o.insert(L("y"), ba.mY);
    o.insert(L("dir"), ba.dirString());
    return o;
}


int pushResize(BuildingDocument *doc, const QPoint &offset, const QSize &newSize)
{
    QUndoStack *undoStack = doc->undoStack();
    Building *building = doc->building();
    const QRect newBounds(QPoint(), newSize);
    QMap<BuildingFloor*, QVector<QVector<Room*> > > grids;
    QMap<BuildingFloor*, QMap<QString,FloorTileGrid*> > grimes;
    for (BuildingFloor *floor : building->floors()) {
        QVector<QVector<Room*> > grid;
        grid.resize(newSize.width());
        for (int x = 0; x < newSize.width(); x++)
            grid[x].resize(newSize.height());
        for (int y = 0; y < floor->height(); y++) {
            for (int x = 0; x < floor->width(); x++) {
                if (newBounds.contains(x + offset.x(), y + offset.y()))
                    grid[x + offset.x()][y + offset.y()] = floor->GetRoomAt(x, y);
            }
        }
        grids[floor] = grid;

        QMap<QString,FloorTileGrid*> grime;
        for (const QString &layerName : floor->grimeLayers()) {
            FloorTileGrid *src = floor->grime()[layerName];
            FloorTileGrid *dest = new FloorTileGrid(newSize.width() + 1, newSize.height() + 1);
            for (int y = 0; y < floor->height() + 1; y++) {
                for (int x = 0; x < floor->width() + 1; x++) {
                    if (newBounds.adjusted(0, 0, 1, 1).contains(x + offset.x(), y + offset.y()))
                        dest->replace(x + offset.x(), y + offset.y(), src->at(x, y));
                }
            }
            grime[layerName] = dest;
        }
        grimes[floor] = grime;
    }

    int removed = 0;
    undoStack->push(new EmitResizeBuilding(doc, true));
    undoStack->push(new ResizeBuilding(doc, offset, newSize));
    for (BuildingFloor *floor : building->floors()) {
        undoStack->push(new ResizeFloor(doc, floor, newSize));
        undoStack->push(new SwapFloorGrid(doc, floor, grids[floor], "Offset Rooms"));
        undoStack->push(new SwapFloorGrime(doc, floor, grimes[floor], "Offset Tiles", true));
        for (int i = floor->objectCount() - 1; i >= 0; --i) {
            BuildingObject *object = floor->object(i);
            if (object->isValidPos(offset)) {
                undoStack->push(new MoveObject(doc, object, object->pos() + offset));
            } else {
                undoStack->push(new RemoveObject(doc, floor, i));
                ++removed;
            }
        }
    }
    if (building->hasBasementAccess()) {
        BasementAccess ba = building->basementAccess();
        ba.mX += offset.x();
        ba.mY += offset.y();
        undoStack->push(new SetBasementAccess(doc, ba));
    }
    undoStack->push(new EmitResizeBuilding(doc, false));
    return removed;
}

int pushCrop(BuildingDocument *doc, const QRect &bounds)
{
    const QPoint offset = -bounds.topLeft();
    const QSize newSize = bounds.size();
    QUndoStack *undoStack = doc->undoStack();
    Building *building = doc->building();

    for (BuildingFloor *floor : building->floors()) {
        QVector<QVector<Room*> > grid;
        grid.resize(floor->width());
        for (int x = 0; x < floor->width(); x++)
            grid[x].resize(floor->height());
        for (int y = bounds.top(); y <= bounds.bottom(); y++)
            for (int x = bounds.left(); x <= bounds.right(); x++)
                grid[x - bounds.left()][y - bounds.top()] = floor->GetRoomAt(x, y);
        undoStack->push(new SwapFloorGrid(doc, floor, grid, "Offset Rooms"));

        QMap<QString,FloorTileGrid*> grime;
        for (const QString &layerName : floor->grimeLayers()) {
            FloorTileGrid *src = floor->grime()[layerName];
            FloorTileGrid *dest = new FloorTileGrid(floor->width() + 1, floor->height() + 1);
            for (int y = bounds.top(); y <= bounds.bottom() + 1; y++)
                for (int x = bounds.left(); x <= bounds.right() + 1; x++)
                    dest->replace(x - bounds.left(), y - bounds.top(), src->at(x, y));
            grime[layerName] = dest;
        }
        undoStack->push(new SwapFloorGrime(doc, floor, grime, "Offset Tiles", true));
    }

    int removed = 0;
    undoStack->push(new EmitResizeBuilding(doc, true));
    undoStack->push(new ResizeBuilding(doc, offset, newSize));
    for (BuildingFloor *floor : building->floors()) {
        undoStack->push(new ResizeFloor(doc, floor, newSize));
        for (int i = floor->objectCount() - 1; i >= 0; --i) {
            BuildingObject *object = floor->object(i);
            if (object->isValidPos(offset)) {
                undoStack->push(new MoveObject(doc, object, object->pos() + offset));
            } else {
                undoStack->push(new RemoveObject(doc, floor, i));
                ++removed;
            }
        }
    }
    if (building->hasBasementAccess()) {
        BasementAccess ba = building->basementAccess();
        ba.mX += offset.x();
        ba.mY += offset.y();
        undoStack->push(new SetBasementAccess(doc, ba));
    }
    undoStack->push(new EmitResizeBuilding(doc, false));
    undoStack->push(new ChangeRoomSelection(doc, doc->roomSelection().translated(offset)));
    return removed;
}

QRect minimumBounds(Building *building)
{
    QRect bounds;
    QRect tileBounds;
    QRect vertObjects, horzObjects;
    for (BuildingFloor *floor : building->floors()) {
        for (int y = 0; y < floor->height(); y++)
            for (int x = 0; x < floor->width(); x++)
                if (floor->GetRoomAt(x, y))
                    bounds |= QRect(x, y, 1, 1);
        for (BuildingObject *object : floor->objects()) {
            if (object->asDoor() || object->asWindow()) {
                if (object->isN())
                    horzObjects |= object->bounds();
                else
                    vertObjects |= object->bounds();
            } else if (object->asWall()) {
                if (object->isN())
                    vertObjects |= object->bounds();
                else
                    horzObjects |= object->bounds();
            } else {
                bounds |= object->bounds() & floor->bounds();
            }
        }
        for (int y = 0; y < floor->height() + 1; y++)
            for (int x = 0; x < floor->width() + 1; x++)
                for (const QString &layerName : floor->grimeLayers())
                    if (!floor->grimeAt(layerName, x, y).isEmpty())
                        tileBounds |= QRect(x, y, 1, 1);
    }
    if (tileBounds.width() > 1) tileBounds.adjust(0, 0, -1, 0);
    if (tileBounds.height() > 1) tileBounds.adjust(0, 0, 0, -1);
    bounds |= tileBounds;
    if (horzObjects.bottom() > (bounds | vertObjects).bottom())
        horzObjects.adjust(0, 0, 0, -1);
    if (vertObjects.right() > (bounds | horzObjects).right())
        vertObjects.adjust(0, 0, -1, 0);
    bounds |= horzObjects | vertObjects;
    return bounds & building->bounds();
}


RoofObject::RoofType roofTypeParam(const QString &name)
{
    for (int i = 0; i < RoofObject::InvalidType; ++i)
        if (RoofObject::typeToString(RoofObject::RoofType(i)).compare(name, Qt::CaseInsensitive) == 0)
            return RoofObject::RoofType(i);
    throw Error(InvalidParams, QStringLiteral("Unknown roof type '%1' (see roof.types)").arg(name));
}

RoofObject::RoofDepth depthParam(const QJsonObject &p)
{
    const QJsonValue v = p.value(L("depth"));
    if (v.isString()) {
        const RoofObject::RoofDepth d = RoofObject::depthFromString(v.toString());
        if (d == RoofObject::InvalidDepth)
            throw Error(InvalidParams, QStringLiteral("Unknown depth '%1'").arg(v.toString()));
        return d;
    }
    const double d = v.toDouble(-1);
    const int d2 = qRound(d * 2);
    if (d < 0 || d2 > 6 || qAbs(d * 2 - d2) > 0.01)
        throw Error(InvalidParams, QStringLiteral("depth must be 0..3 in steps of 0.5"));
    return RoofObject::RoofDepth(d2);
}

void applyRoofDepth(RoofObject *roof, RoofObject::RoofDepth target)
{
    for (int i = 0; i < 8 && roof->depth() != target; ++i) {
        const RoofObject::RoofDepth before = roof->depth();
        if (before == RoofObject::InvalidDepth || before < target)
            roof->depthUp();
        else
            roof->depthDown();
        if (roof->depth() == before)
            break;
    }
    if (roof->depth() != target)
        throw Error(InvalidParams, QStringLiteral("Depth %1 is not possible for a %2 roof of %3x%4 (got %5)")
                    .arg(RoofObject::depthToString(target), roof->typeToString())
                    .arg(roof->width()).arg(roof->height()).arg(roof->depthToString()));
}

void applyRoofParams(RoofObject *roof, const QJsonObject &p, bool typeChanged)
{
    BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
    bool halfDepth = roof->isHalfDepth();
    RoofObject::RoofDepth depth = RoofObject::InvalidDepth;
    if (p.contains(L("depth"))) {
        depth = depthParam(p);
        halfDepth = depth == RoofObject::Point5 || depth == RoofObject::OnePoint5 || depth == RoofObject::TwoPoint5;
    }
    const int w = intParam(p, "w", roof->width());
    const int h = intParam(p, "h", roof->height());
    if (w < 1 || h < 1)
        throw Error(InvalidParams, QStringLiteral("w and h must be >= 1"));
    if (typeChanged || depth != RoofObject::InvalidDepth || w != roof->width() || h != roof->height())
        roof->resize(w, h, halfDepth);
    if (depth != RoofObject::InvalidDepth)
        applyRoofDepth(roof, depth);
    if (typeChanged)
        roof->setDefaultCaps();
    if (p.contains(L("cappedW")) && boolParam(p, "cappedW", true) != roof->isCappedW()) roof->toggleCappedW();
    if (p.contains(L("cappedN")) && boolParam(p, "cappedN", true) != roof->isCappedN()) roof->toggleCappedN();
    if (p.contains(L("cappedE")) && boolParam(p, "cappedE", true) != roof->isCappedE()) roof->toggleCappedE();
    if (p.contains(L("cappedS")) && boolParam(p, "cappedS", true) != roof->isCappedS()) roof->toggleCappedS();
    if (p.contains(L("capTiles")))
        roof->setCapTiles(entryParam(mgr->catRoofCaps(), stringParam(p, "capTiles", QString())));
    if (p.contains(L("slopeTiles")))
        roof->setSlopeTiles(entryParam(mgr->catRoofSlopes(), stringParam(p, "slopeTiles", QString())));
    if (p.contains(L("topTiles")))
        roof->setTopTiles(entryParam(mgr->catRoofTops(), stringParam(p, "topTiles", QString())));
}


QVector<QPair<QString, QString> > squareTiles(BuildingFloor *floor, int x, int y)
{
    QVector<QPair<QString, QString> > out;
    const QStringList sections = BuildingMap::requiredLayerNames();
    if (x >= 0 && x < floor->squares.size() && y >= 0 && y < floor->squares[x].size()) {
        const BuildingFloor::Square &sq = floor->squares[x][y];
        for (int i = 0; i < sections.size() && i < BuildingFloor::Square::MaxSection; ++i) {
            BuildingTile *t = i < sq.mTiles.size() ? sq.mTiles.at(i) : nullptr;
            if (!t && i < sq.mEntries.size() && i < sq.mEntryEnum.size()) {
                BuildingTileEntry *e = sq.mEntries.at(i);
                if (e && !e->isNone())
                    t = e->tile(sq.mEntryEnum.at(i));
            }
            if (t && !t->isNone())
                out.append(qMakePair(sections.at(i), t->name()));
        }
    }
    for (const QString &layer : floor->grimeLayers()) {
        const QString name = floor->grimeAt(layer, x, y);
        if (!name.isEmpty())
            out.append(qMakePair(layer, name));
    }
    return out;
}

bool isLightSwitch(const QString &tileName)
{
    QString tilesetName;
    int index = -1;
    if (!BuildingTilesMgr::parseTileName(tileName, tilesetName, index))
        return false;
    if (tilesetName != QLatin1String("lighting_indoor_01"))
        return false;
    return index >= 0 && index <= 7;
}

struct RoomPart
{
    BuildingFloor *floor;
    Room *room;
    QRegion region;
};

QList<RoomPart> roomParts(Building *b)
{
    QList<RoomPart> parts;
    for (BuildingFloor *floor : b->floors()) {
        for (Room *room : b->rooms()) {
            BuildingRoomDefecator rd(floor, room);
            rd.defecate();
            for (const QRegion &rgn : qAsConst(rd.mRegions))
                parts.append(RoomPart{floor, room, rgn});
        }
    }
    return parts;
}

bool regionHasLightSwitch(BuildingFloor *floor, const QRegion &region)
{
    for (const QRect &r : region)
        for (int y = r.top(); y <= r.bottom(); ++y)
            for (int x = r.left(); x <= r.right(); ++x)
                for (const auto &t : squareTiles(floor, x, y))
                    if (isLightSwitch(t.second))
                        return true;
    return false;
}

QJsonArray unlitRooms(Building *b)
{
    for (BuildingFloor *floor : b->floors())
        floor->LayoutToSquares();
    QJsonArray list;
    for (const RoomPart &part : roomParts(b)) {
        if (regionHasLightSwitch(part.floor, part.region))
            continue;
        QJsonObject o;
        o.insert(L("level"), part.floor->level());
        o.insert(L("room"), b->indexOf(part.room));
        o.insert(L("name"), part.room->Name);
        o.insert(L("internalName"), part.room->internalName);
        o.insert(L("bounds"), rectJson(part.region.boundingRect()));
        int cells = 0;
        for (const QRect &r : part.region)
            cells += r.width() * r.height();
        o.insert(L("cells"), cells);
        list.append(o);
    }
    return list;
}

bool wallInfoSet(const BuildingFloor::Square::WallInfo &w)
{
    return (w.entry && !w.entry->isNone()) || w.furniture || w.furnitureBldgTile;
}


struct ClipLevel
{
    int relLevel = 0;
    QVector<QVector<int> > rooms;
    QMap<QString, FloorTileGrid*> tiles;
    QList<BuildingObject*> objects;
};

struct RoomsClipboard
{
    QSize size;
    QRegion region;
    QList<Room*> rooms;
    QList<Room*> sources;
    Building *sourceBuilding = nullptr;
    QList<ClipLevel> levels;

    void clear()
    {
        for (ClipLevel &cl : levels) {
            qDeleteAll(cl.tiles);
            qDeleteAll(cl.objects);
        }
        levels.clear();
        qDeleteAll(rooms);
        rooms.clear();
        sources.clear();
        region = QRegion();
        size = QSize();
        sourceBuilding = nullptr;
    }

    bool isEmpty() const { return levels.isEmpty(); }
};

RoomsClipboard &clipboard()
{
    static RoomsClipboard clip;
    return clip;
}

QJsonObject clipboardInfo()
{
    RoomsClipboard &clip = clipboard();
    QJsonObject o;
    o.insert(L("w"), clip.size.width());
    o.insert(L("h"), clip.size.height());
    o.insert(L("levels"), clip.levels.size());
    o.insert(L("rooms"), clip.rooms.size());
    int layers = 0, objects = 0;
    for (const ClipLevel &cl : clip.levels) {
        layers += cl.tiles.size();
        objects += cl.objects.size();
    }
    o.insert(L("tileLayers"), layers);
    o.insert(L("objects"), objects);
    return o;
}

void copyToClipboard(BuildingDocument *doc, const QRegion &area, const QList<BuildingFloor*> &floors,
                     int baseLevel, bool withTiles, bool withObjects)
{
    RoomsClipboard &clip = clipboard();
    clip.clear();
    Building *b = doc->building();
    const QRect r = area.boundingRect();
    clip.size = r.size();
    clip.region = area.translated(-r.topLeft());
    clip.sourceBuilding = b;
    QHash<Room*, int> indexes;
    for (BuildingFloor *floor : floors) {
        ClipLevel cl;
        cl.relLevel = floor->level() - baseLevel;
        cl.rooms.resize(r.width());
        for (int x = 0; x < r.width(); ++x) {
            cl.rooms[x] = QVector<int>(r.height(), -2);
            for (int y = 0; y < r.height(); ++y) {
                const QPoint src = r.topLeft() + QPoint(x, y);
                if (!area.contains(src) || !floor->bounds().contains(src))
                    continue;
                Room *room = floor->GetRoomAt(src);
                cl.rooms[x][y] = -1;
                if (room) {
                    if (!indexes.contains(room)) {
                        indexes.insert(room, clip.rooms.size());
                        clip.rooms.append(new Room(room));
                        clip.sources.append(room);
                    }
                    cl.rooms[x][y] = indexes.value(room);
                }
            }
        }
        if (withTiles) {
            for (const QString &layer : floor->grimeLayers()) {
                FloorTileGrid *tiles = floor->grimeAt(layer, r, area);
                if (tiles->isEmpty())
                    delete tiles;
                else
                    cl.tiles.insert(layer, tiles);
            }
        }
        if (withObjects) {
            for (BuildingObject *object : floor->objects()) {
                if (!area.intersects(object->bounds()))
                    continue;
                BuildingObject *copy = object->clone();
                copy->setPos(object->pos() - r.topLeft());
                copy->setFloor(nullptr);
                cl.objects.append(copy);
            }
        }
        clip.levels.append(cl);
    }
}

void pushEraseArea(BuildingDocument *doc, const QRegion &area, const QList<BuildingFloor*> &floors,
                   bool withTiles, bool withObjects)
{
    QUndoStack *undoStack = doc->undoStack();
    for (BuildingFloor *floor : floors) {
        QVector<QVector<Room*> > grid = floor->grid();
        bool changed = false;
        for (const QRect &rr : area) {
            const QRect r = rr & floor->bounds();
            for (int x = r.left(); x <= r.right(); ++x)
                for (int y = r.top(); y <= r.bottom(); ++y)
                    if (grid[x][y]) {
                        grid[x][y] = nullptr;
                        changed = true;
                    }
        }
        if (changed)
            undoStack->push(new SwapFloorGrid(doc, floor, grid, "Cut Rooms"));
        if (withTiles) {
            const QRegion tileArea = area & floor->bounds(1, 1);
            for (const QString &layer : floor->grimeLayers())
                paintRegion(doc, floor, layer, tileArea, QString(), "Cut Tiles");
        }
        if (withObjects) {
            for (int i = floor->objectCount() - 1; i >= 0; --i)
                if (area.intersects(floor->object(i)->bounds()))
                    undoStack->push(new RemoveObject(doc, floor, i));
        }
    }
}


struct Issues
{
    QJsonArray list;
    int errors = 0, warnings = 0, infos = 0;
    int limit = 500;
    bool truncated = false;

    void add(const char *severity, const char *type, const QString &message, int level = -1,
             int x = -1, int y = -1, const QJsonObject &extra = QJsonObject())
    {
        const QString s = L(severity);
        if (s == QLatin1String("error")) ++errors;
        else if (s == QLatin1String("warning")) ++warnings;
        else ++infos;
        if (list.size() >= limit) {
            truncated = true;
            return;
        }
        QJsonObject o = extra;
        o.insert(L("severity"), s);
        o.insert(L("type"), L(type));
        o.insert(L("message"), message);
        if (level >= 0) o.insert(L("level"), level);
        if (x >= 0) o.insert(L("x"), x);
        if (y >= 0) o.insert(L("y"), y);
        list.append(o);
    }
};

void checkBuilding(Building *b, Issues &issues, bool wallGaps)
{
    for (BuildingFloor *floor : b->floors())
        floor->LayoutToSquares();

    QSet<Room*> usedRooms;
    for (BuildingFloor *floor : b->floors()) {
        const int level = floor->level();
        QSet<QPair<int,int> > doorW, doorN;
        for (BuildingObject *o : floor->objects()) {
            if (o->asDoor() || o->asWindow()) {
                if (o->dir() == BuildingObject::W) doorW.insert(qMakePair(o->x(), o->y()));
                if (o->dir() == BuildingObject::N) doorN.insert(qMakePair(o->x(), o->y()));
            }
        }
        for (int x = 0; x < floor->width(); ++x) {
            for (int y = 0; y < floor->height(); ++y) {
                Room *room = floor->GetRoomAt(x, y);
                if (!room)
                    continue;
                usedRooms.insert(room);
                bool hasFloor = false;
                for (const auto &t : squareTiles(floor, x, y))
                    if (t.first == QLatin1String("Floor"))
                        hasFloor = true;
                if (!hasFloor)
                    issues.add("error", "noFloorTile", QStringLiteral("Room '%1' has no floor tile here (gap)").arg(room->internalName), level, x, y);
                if (!wallGaps)
                    continue;
                struct Edge { int nx, ny, sx, sy; bool west; const char *side; };
                const Edge edges[] = {
                    {x - 1, y, x, y, true, "W"},
                    {x, y - 1, x, y, false, "N"},
                    {x + 1, y, x + 1, y, true, "E"},
                    {x, y + 1, x, y + 1, false, "S"},
                };
                for (const Edge &e : edges) {
                    Room *other = floor->contains(e.nx, e.ny) ? floor->GetRoomAt(e.nx, e.ny) : nullptr;
                    if (other == room)
                        continue;
                    if (e.sx >= floor->squares.size() || e.sy >= floor->squares[e.sx].size())
                        continue;
                    const BuildingFloor::Square &sq = floor->squares[e.sx][e.sy];
                    bool covered = wallInfoSet(e.west ? sq.mWallW : sq.mWallN);
                    if (!covered)
                        covered = (e.west ? doorW : doorN).contains(qMakePair(e.sx, e.sy));
                    if (!covered) {
                        const QString wallsLayer = L("Walls");
                        const QString walls2Layer = L("Walls2");
                        covered = !floor->grimeAt(wallsLayer, e.sx, e.sy).isEmpty()
                                || !floor->grimeAt(walls2Layer, e.sx, e.sy).isEmpty();
                    }
                    if (!covered) {
                        QJsonObject extra;
                        extra.insert(L("side"), L(e.side));
                        issues.add("warning", "wallGap", QStringLiteral("No wall on the %1 side of room '%2'")
                                   .arg(L(e.side), room->internalName), level, x, y, extra);
                    }
                }
            }
        }

        bool exteriorDoor = false;
        for (BuildingObject *o : floor->objects()) {
            QJsonObject extra;
            extra.insert(L("index"), floor->indexOf(o));
            extra.insert(L("objectType"), objectType(o));
            if (!o->isValidPos())
                issues.add("error", "invalidObject", QStringLiteral("%1 is outside the floor or badly placed").arg(objectType(o)), level, o->x(), o->y(), extra);
            if (o->asStairs() && floor->isTopFloor())
                issues.add("warning", "stairsNoFloorAbove", QStringLiteral("Stairs on the top floor lead nowhere"), level, o->x(), o->y(), extra);
            if (Door *door = o->asDoor()) {
                const QPoint in(door->x(), door->y());
                const QPoint out = door->isW() ? in - QPoint(1, 0) : in - QPoint(0, 1);
                Room *a = floor->contains(in.x(), in.y()) ? floor->GetRoomAt(in) : nullptr;
                Room *c = floor->contains(out.x(), out.y()) ? floor->GetRoomAt(out) : nullptr;
                if ((a == nullptr) != (c == nullptr))
                    exteriorDoor = true;
                if (!a && !c)
                    issues.add("warning", "doorNoRoom", QStringLiteral("Door with no room on either side"), level, door->x(), door->y(), extra);
            }
            if (Window *window = o->asWindow()) {
                const QPoint in(window->x(), window->y());
                const QPoint out = window->isW() ? in - QPoint(1, 0) : in - QPoint(0, 1);
                Room *a = floor->contains(in.x(), in.y()) ? floor->GetRoomAt(in) : nullptr;
                Room *c = floor->contains(out.x(), out.y()) ? floor->GetRoomAt(out) : nullptr;
                if (!a && !c)
                    issues.add("warning", "windowNoRoom", QStringLiteral("Window with no room on either side"), level, window->x(), window->y(), extra);
            }
        }
        for (int i = 0; i < floor->objectCount(); ++i)
            for (int j = i + 1; j < floor->objectCount(); ++j)
                if (!floor->object(i)->asRoof() && floor->object(i)->sameAs(floor->object(j))) {
                    QJsonObject extra;
                    extra.insert(L("index"), i);
                    extra.insert(L("duplicateOf"), j);
                    issues.add("warning", "duplicateObject", QStringLiteral("Two identical objects in the same place"),
                               level, floor->object(i)->x(), floor->object(i)->y(), extra);
                }
        if (level == 0 && !exteriorDoor) {
            bool anyRoom = false;
            for (int x = 0; x < floor->width() && !anyRoom; ++x)
                for (int y = 0; y < floor->height() && !anyRoom; ++y)
                    anyRoom = floor->GetRoomAt(x, y) != nullptr;
            if (anyRoom)
                issues.add("warning", "noExteriorDoor", QStringLiteral("No door to the outside on the ground floor"), level);
        }
    }

    for (Room *room : b->rooms()) {
        QJsonObject extra;
        extra.insert(L("room"), b->indexOf(room));
        if (!usedRooms.contains(room))
            issues.add("info", "unusedRoom", QStringLiteral("Room '%1' is not painted on any floor").arg(room->Name), -1, -1, -1, extra);
        if (room->internalName.trimmed().isEmpty())
            issues.add("error", "roomNoInternalName", QStringLiteral("Room '%1' has no internal (game) name").arg(room->Name), -1, -1, -1, extra);
        if (!room->tile(Room::Floor) || room->tile(Room::Floor)->isNone())
            issues.add("warning", "roomNoFloorTile", QStringLiteral("Room '%1' uses no floor tile").arg(room->internalName), -1, -1, -1, extra);
    }

    for (const RoomPart &part : roomParts(b)) {
        if (regionHasLightSwitch(part.floor, part.region))
            continue;
        QJsonObject extra;
        extra.insert(L("room"), b->indexOf(part.room));
        extra.insert(L("bounds"), rectJson(part.region.boundingRect()));
        const QRect br = part.region.boundingRect();
        issues.add("warning", "unlitRoom", QStringLiteral("Room '%1' has no light switch").arg(part.room->internalName),
                   part.floor->level(), br.x(), br.y(), extra);
    }

    for (const QString &tilesetName : b->tilesetNames()) {
        if (!Tiled::Internal::TileMetaInfoMgr::instance()->tileset(tilesetName)) {
            QJsonObject extra;
            extra.insert(L("tileset"), tilesetName);
            issues.add("error", "missingTileset", QStringLiteral("Tileset '%1' is not loaded").arg(tilesetName), -1, -1, -1, extra);
        }
    }
}

// ---- documents and views

bool gFollowEdits = true;

struct ViewRef
{
    QGraphicsView *view = nullptr;
    Tiled::Internal::Zoomable *zoomable = nullptr;
    BuildingBaseScene *scene = nullptr;
};

// Views (iso, tile, attribute, ortho) that show doc; the visible ones when any is visible.
QList<ViewRef> docViews(BuildingDocument *doc)
{
    QList<ViewRef> all, visible;
    BuildingEditorWindow *window = BuildingEditorWindow::instance();
    if (!window)
        return all;
    auto add = [&](QGraphicsView *view, Tiled::Internal::Zoomable *zoomable, BuildingBaseScene *scene) {
        if (!scene || scene->document() != doc || !zoomable)
            return;
        ViewRef v;
        v.view = view;
        v.zoomable = zoomable;
        v.scene = scene;
        all << v;
        if (view->isVisible())
            visible << v;
    };
    for (BuildingIsoView *view : window->findChildren<BuildingIsoView*>())
        add(view, view->zoomable(), view->scene());
    for (BuildingOrthoView *view : window->findChildren<BuildingOrthoView*>())
        add(view, view->zoomable(), view->scene());
    return visible.isEmpty() ? all : visible;
}

QList<ViewRef> requireViews(BuildingDocument *doc)
{
    const QList<ViewRef> views = docViews(doc);
    if (views.isEmpty())
        throw Error(NoDocument, QStringLiteral("No view shows the active building"));
    return views;
}

void centerViews(BuildingDocument *doc, const QPoint &tile, int level)
{
    for (const ViewRef &v : docViews(doc))
        if (v.scene->renderer())
            v.view->centerOn(v.scene->renderer()->tileToScene(tile, level));
}

QJsonObject docEntry(BuildingDocument *doc, int index)
{
    QJsonObject o;
    o.insert(L("index"), index);
    o.insert(L("path"), QDir::toNativeSeparators(doc->fileName()));
    o.insert(L("modified"), doc->isModified());
    o.insert(L("active"), doc == BuildingDocumentMgr::instance()->currentDocument());
    o.insert(L("level"), doc->currentLevel());
    o.insert(L("floors"), doc->building()->floorCount());
    return o;
}

} // namespace

namespace BuildingEditor {

void registerBuildingEdMethods2(Server *s)
{
    s->addMethod(L("building.resize"), L("Resize the building (Resize Building). offsetX/offsetY move the old content inside the new size."), true,
                 schemaObject(props({{"width", T("integer")}, {"height", T("integer")},
                                     {"offsetX", T("integer", "Where the old x=0 lands; default 0")},
                                     {"offsetY", T("integer", "Where the old y=0 lands; default 0")},
                                     {"allowCrop", T("boolean", "Must be true when content would fall outside; default false")}}),
                              req({"width", "height"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QSize newSize(intParam(p, "width"), intParam(p, "height"));
        const QPoint offset(intParam(p, "offsetX", 0), intParam(p, "offsetY", 0));
        if (newSize.width() < 1 || newSize.height() < 1 || newSize.width() > MAX_BUILDING_DIMENSION || newSize.height() > MAX_BUILDING_DIMENSION)
            throw Error(InvalidParams, QStringLiteral("Size must be 1..%1").arg(MAX_BUILDING_DIMENSION));
        const bool crops = !QRect(QPoint(), newSize).contains(b->bounds().translated(offset));
        if (crops && !boolParam(p, "allowCrop", false))
            throw Error(OutOfBounds, QStringLiteral("Content outside the new size would be cropped; pass allowCrop: true"));
        if (newSize == b->size() && offset.isNull())
            return ok();
        QJsonObject info;
        info.insert(L("width"), newSize.width());
        info.insert(L("height"), newSize.height());
        info.insert(L("crops"), crops);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("resize building to %1x%2").arg(newSize.width()).arg(newSize.height()), info);
        info.insert(L("objectsRemoved"), pushResize(doc, offset, newSize));
        return info;
    });

    s->addMethod(L("building.rotate"), L("Rotate the whole building 90 degrees (Rotate Right / Rotate Left)."), true,
                 schemaObject(props({{"dir", T("string", "right (default) or left")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QString dir = stringParam(p, "dir", L("right")).toLower();
        if (dir != QLatin1String("right") && dir != QLatin1String("left"))
            throw Error(InvalidParams, QStringLiteral("dir must be right or left"));
        std::unique_ptr<TransformBuildingContents> command(
                    new TransformBuildingContents(doc, true, dir == QLatin1String("right")));
        QString error;
        if (!command->prepare(error))
            throw Error(InvalidParams, error);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("rotate %1").arg(dir));
        doc->undoStack()->push(command.release());
        QJsonObject r;
        r.insert(L("width"), doc->building()->width());
        r.insert(L("height"), doc->building()->height());
        return r;
    });

    s->addMethod(L("building.flip"), L("Mirror the whole building (Flip Horizontal / Flip Vertical)."), true,
                 schemaObject(props({{"axis", T("string", "horizontal (default, mirrors west-east) or vertical")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QString axis = stringParam(p, "axis", L("horizontal")).toLower();
        if (axis != QLatin1String("horizontal") && axis != QLatin1String("vertical"))
            throw Error(InvalidParams, QStringLiteral("axis must be horizontal or vertical"));
        std::unique_ptr<TransformBuildingContents> command(
                    new TransformBuildingContents(doc, false, axis == QLatin1String("horizontal")));
        QString error;
        if (!command->prepare(error))
            throw Error(InvalidParams, error);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("flip %1").arg(axis));
        doc->undoStack()->push(command.release());
        return ok();
    });

    s->addMethod(L("building.crop"), L("Crop the building: crop = selection (room selection), minimum (smallest box with content) or rect (x, y, w, h)."), true,
                 schemaObject(props({{"crop", T("string", "selection, minimum or rect")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}}),
                              req({"crop"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QString mode = stringParam(p, "crop").toLower();
        QRect bounds;
        if (mode == QLatin1String("selection")) {
            if (doc->roomSelection().isEmpty())
                throw Error(InvalidParams, QStringLiteral("The room selection is empty (see rooms.select)"));
            bounds = doc->roomSelection().boundingRect() & b->bounds();
        } else if (mode == QLatin1String("minimum")) {
            bounds = minimumBounds(b);
        } else if (mode == QLatin1String("rect")) {
            bounds = rectParam(p) & b->bounds();
        } else {
            throw Error(InvalidParams, QStringLiteral("crop must be selection, minimum or rect"));
        }
        if (bounds.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Nothing to crop to (empty area)"));
        QJsonObject info;
        info.insert(L("bounds"), rectJson(bounds));
        if (bounds == b->bounds())
            return info;
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("crop to %1,%2 %3x%4").arg(bounds.x()).arg(bounds.y()).arg(bounds.width()).arg(bounds.height()), info);
        info.insert(L("objectsRemoved"), pushCrop(doc, bounds));
        return info;
    });

    s->addMethod(L("building.properties"), L("Building tiles (Building Properties), key values, basement access and size."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        QJsonObject r;
        r.insert(L("width"), b->width());
        r.insert(L("height"), b->height());
        r.insert(L("floors"), b->floorCount());
        r.insert(L("tiles"), buildingTilesJson(b));
        r.insert(L("keyValues"), keyValuesJson(b->properties()));
        r.insert(L("basementAccess"), basementJson(b));
        return r;
    });

    s->addMethod(L("building.setProperties"), L("Set building tiles by slot, like the Building Properties dialog (roofs follow RoofCap/RoofSlope)."), true,
                 schemaObject(props({{"tiles", T("object", "{slot: tile}; slots from building.properties; empty tile = none")}}), req({"tiles"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QJsonObject tiles = p.value(L("tiles")).toObject();
        if (tiles.isEmpty())
            throw Error(InvalidParams, QStringLiteral("tiles must be a non-empty object"));
        QList<QPair<int, BuildingTileEntry*> > changes;
        for (auto it = tiles.constBegin(); it != tiles.constEnd(); ++it) {
            const int e = buildingSlot(b, it.key());
            changes.append(qMakePair(e, buildingSlotEntry(b, e, it.value().toString())));
        }
        QJsonArray changed;
        for (const auto &c : changes)
            if (b->tile(c.first) != c.second)
                changed.append(b->enumToString(c.first));
        QJsonObject info;
        info.insert(L("changed"), changed);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("set %1 building tiles").arg(changed.size()), info);
        for (const auto &c : changes)
            pushBuildingTile(doc, c.first, c.second);
        info.insert(L("tiles"), buildingTilesJson(b));
        return info;
    });

    s->addMethod(L("building.keyValues"), L("Building key values (KeyValues dialog)."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        QJsonObject r;
        r.insert(L("keyValues"), keyValuesJson(doc->building()->properties()));
        return r;
    });

    s->addMethod(L("building.setKeyValues"), L("Set, replace or remove building key values."), true,
                 schemaObject(props({{"values", T("object", "{key: value}")},
                                     {"remove", T("array", "Keys to remove")},
                                     {"replace", T("boolean", "true = values becomes the whole set; default false (merge)")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Tiled::Properties properties = boolParam(p, "replace", false) ? Tiled::Properties() : doc->building()->properties();
        const QJsonObject values = p.value(L("values")).toObject();
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
            if (it.key().trimmed().isEmpty())
                throw Error(InvalidParams, QStringLiteral("Empty key"));
            const QJsonValue v = it.value();
            QString value;
            if (v.isString()) value = v.toString();
            else if (v.isBool()) value = v.toBool() ? L("true") : L("false");
            else if (v.isDouble()) value = QString::number(v.toDouble());
            else throw Error(InvalidParams, QStringLiteral("Value of '%1' must be a string, number or boolean").arg(it.key()));
            properties.insert(it.key(), value);
        }
        for (const QJsonValue &k : p.value(L("remove")).toArray())
            properties.remove(k.toString());
        QJsonObject info;
        info.insert(L("keyValues"), keyValuesJson(properties));
        if (properties == doc->building()->properties())
            return info;
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("change key values"), info);
        doc->undoStack()->push(new ChangeBuildingKeyValues(doc, properties));
        return info;
    });

    s->addMethod(L("floor.remove"), L("Remove a floor (Remove Current Floor). Default: the current floor."), true,
                 schemaObject(props({{"level", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        BuildingFloor *floor = floorParam(doc, p);
        if (b->floorCount() <= 1)
            throw Error(InvalidParams, QStringLiteral("The building must keep at least one floor"));
        const int level = floor->level();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("remove floor %1 (%2 objects)").arg(level).arg(floor->objectCount()));
        doc->undoStack()->push(new RemoveFloor(doc, level));
        QJsonObject r;
        r.insert(L("floors"), b->floorCount());
        r.insert(L("currentLevel"), doc->currentLevel());
        return r;
    });

    s->addMethod(L("floor.move"), L("Move a floor to another position in the stack (Floors dialog Move Up/Down)."), true,
                 schemaObject(props({{"level", T("integer")}, {"to", T("integer", "New level index")}}), req({"level", "to"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const int level = floorParam(doc, p)->level();
        const int to = intParam(p, "to");
        if (to < 0 || to >= b->floorCount())
            throw Error(OutOfBounds, QStringLiteral("to must be 0..%1").arg(b->floorCount() - 1));
        if (to == level)
            return ok();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("move floor %1 to %2").arg(level).arg(to));
        doc->undoStack()->push(new ReorderFloor(doc, level, to));
        QJsonObject r;
        r.insert(L("level"), to);
        return r;
    });

    s->addMethod(L("floor.addBelow"), L("Insert an empty floor below a level (Add Floor Below). Default: below the current floor."), true,
                 schemaObject(props({{"level", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const int level = floorParam(doc, p)->level();
        if (b->floorCount() >= MAX_BUILDING_FLOORS)
            throw Error(OutOfBounds, QStringLiteral("At most %1 floors").arg(MAX_BUILDING_FLOORS));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("insert floor at %1").arg(level));
        BuildingFloor *floor = new BuildingFloor(b, level);
        doc->undoStack()->push(new InsertFloor(doc, level, floor));
        doc->setSelectedObjects(QSet<BuildingObject*>());
        doc->setCurrentFloor(floor);
        QJsonObject r;
        r.insert(L("level"), level);
        r.insert(L("floors"), b->floorCount());
        return r;
    });

    s->addMethod(L("basement.access"), L("Basement access (x, y, dir) or null."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonObject r;
        r.insert(L("basementAccess"), basementJson(requireDoc()->building()));
        return r;
    });

    s->addMethod(L("basement.setAccess"), L("Set the basement access (Basement Access North/West/None, Basement Access tool)."), true,
                 schemaObject(props({{"dir", T("string", "N, W or none")}, {"x", T("integer")}, {"y", T("integer")}}), req({"dir"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QString dir = stringParam(p, "dir").toUpper();
        BasementAccess ba;
        if (dir != QLatin1String("NONE")) {
            if (dir == QLatin1String("N")) ba.mDirection = BuildingObject::N;
            else if (dir == QLatin1String("W")) ba.mDirection = BuildingObject::W;
            else throw Error(InvalidParams, QStringLiteral("dir must be N, W or none"));
            ba.mX = intParam(p, "x", 0);
            ba.mY = intParam(p, "y", 0);
            if (ba.mX < 0 || ba.mY < 0 || ba.mX > b->width() || ba.mY > b->height())
                throw Error(OutOfBounds, QStringLiteral("Position outside the building"));
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("set basement access %1").arg(dir));
        doc->undoStack()->push(new SetBasementAccess(doc, ba));
        QJsonObject r;
        r.insert(L("basementAccess"), basementJson(b));
        return r;
    });

    s->addMethod(L("basement.moveAccess"), L("Move the basement access by dx, dy (Move Basement Access)."), true,
                 schemaObject(props({{"dx", T("integer")}, {"dy", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        if (!b->hasBasementAccess())
            throw Error(NotFound, QStringLiteral("The building has no basement access (see basement.setAccess)"));
        BasementAccess ba = b->basementAccess();
        ba.mX += intParam(p, "dx", 0);
        ba.mY += intParam(p, "dy", 0);
        if (ba.mX < 0 || ba.mY < 0 || ba.mX > b->width() || ba.mY > b->height())
            throw Error(OutOfBounds, QStringLiteral("Position outside the building"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("move basement access to %1,%2").arg(ba.mX).arg(ba.mY));
        doc->undoStack()->push(new SetBasementAccess(doc, ba));
        QJsonObject r;
        r.insert(L("basementAccess"), basementJson(b));
        return r;
    });

    s->addMethod(L("room.edit"), L("Change a room: name, internalName, color and tiles (Rooms dialog). exterior/exteriorTrim set the building-wide exterior wall."), true,
                 schemaObject(props({{"room", T("string", "Index, name or internalName")},
                                     {"name", T("string")}, {"internalName", T("string")}, {"color", T("string", "#rrggbb")},
                                     {"interior", T("string", "Entry in interior_walls")},
                                     {"interiorTrim", T("string", "Entry in interior_wall_trim")},
                                     {"floor", T("string", "Entry in floors")},
                                     {"grimeFloor", T("string")}, {"grimeWall", T("string")}, {"ceiling", T("string")},
                                     {"tiles", T("object", "{slot: tile} with Room slots (InteriorWall, InteriorWallTrim, Floor, GrimeFloor, GrimeWall, Ceiling)")},
                                     {"exterior", T("string", "Building ExteriorWall entry (shared by all rooms)")},
                                     {"exteriorTrim", T("string", "Building ExteriorWallTrim entry")}}),
                              req({"room"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        Room *room = roomParam(doc, p);
        BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
        Room data(room);
        if (p.contains(L("name"))) data.Name = stringParam(p, "name");
        if (p.contains(L("internalName"))) {
            data.internalName = stringParam(p, "internalName").trimmed();
            if (data.internalName.isEmpty())
                throw Error(InvalidParams, QStringLiteral("internalName cannot be empty"));
        }
        if (p.contains(L("color"))) {
            const QColor c(stringParam(p, "color"));
            if (!c.isValid())
                throw Error(InvalidParams, QStringLiteral("color must be #rrggbb"));
            data.Color = c.rgb();
        }
        const struct { const char *key; int slot; } keys[] = {
            {"interior", Room::InteriorWall}, {"interiorTrim", Room::InteriorWallTrim}, {"floor", Room::Floor},
            {"grimeFloor", Room::GrimeFloor}, {"grimeWall", Room::GrimeWall}, {"ceiling", Room::Ceiling}};
        for (const auto &k : keys)
            if (p.contains(L(k.key)))
                data.setTile(k.slot, entryParam(mgr->category(Room::categoryEnum(k.slot)), stringParam(p, k.key, QString())));
        const QJsonObject tiles = p.value(L("tiles")).toObject();
        for (auto it = tiles.constBegin(); it != tiles.constEnd(); ++it) {
            const int slot = roomSlot(it.key());
            data.setTile(slot, entryParam(mgr->category(Room::categoryEnum(slot)), it.value().toString()));
        }
        BuildingTileEntry *exterior = p.contains(L("exterior"))
                ? buildingSlotEntry(b, Building::ExteriorWall, stringParam(p, "exterior", QString())) : nullptr;
        BuildingTileEntry *exteriorTrim = p.contains(L("exteriorTrim"))
                ? buildingSlotEntry(b, Building::ExteriorWallTrim, stringParam(p, "exteriorTrim", QString())) : nullptr;
        const bool roomChanged = data != *room;
        if (ctx.dryRun) {
            QJsonObject info;
            info.insert(L("roomChanged"), roomChanged);
            return dryRunResult(QStringLiteral("edit room %1").arg(room->internalName), info);
        }
        if (roomChanged)
            doc->undoStack()->push(new ChangeRoom(doc, room, &data, ChangeRoom::Change::Tile, 0));
        if (exterior)
            pushBuildingTile(doc, Building::ExteriorWall, exterior);
        if (exteriorTrim)
            pushBuildingTile(doc, Building::ExteriorWallTrim, exteriorTrim);
        return roomInfo(b, room);
    });

    s->addMethod(L("room.delete"), L("Delete a room type and erase it from every floor (Rooms dialog Remove)."), true,
                 schemaObject(props({{"room", T("string", "Index, name or internalName")}}), req({"room"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        Room *room = roomParam(doc, p);
        int cells = 0;
        for (BuildingFloor *floor : b->floors())
            for (int x = 0; x < floor->width(); ++x)
                for (int y = 0; y < floor->height(); ++y)
                    if (floor->GetRoomAt(x, y) == room)
                        ++cells;
        QJsonObject info;
        info.insert(L("cellsErased"), cells);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("delete room %1").arg(room->internalName), info);
        const int index = b->indexOf(room);
        for (BuildingFloor *floor : b->floors()) {
            bool changed = false;
            QVector<QVector<Room*> > grid = floor->grid();
            for (int x = 0; x < grid.size(); x++)
                for (int y = 0; y < grid[x].size(); y++)
                    if (grid[x][y] == room) {
                        grid[x][y] = nullptr;
                        changed = true;
                    }
            if (changed)
                doc->undoStack()->push(new SwapFloorGrid(doc, floor, grid, "Remove Room From Floor"));
        }
        doc->undoStack()->push(new RemoveRoom(doc, index));
        return info;
    });

    s->addMethod(L("roof.types"), L("Every roof type name accepted by roof.add/roof.edit."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        for (int i = 0; i < RoofObject::InvalidType; ++i)
            list.append(RoofObject::typeToString(RoofObject::RoofType(i)));
        QJsonObject r;
        r.insert(L("types"), list);
        return r;
    });

    s->addMethod(L("roof.add"), L("Roof over a rectangle. Any type from roof.types: slopes, peaks, dormers, flat top, Shallow*, *30*, CornerInner*/CornerOuter*, CornerSlope30*."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"type", T("string")},
                                     {"depth", T("number", "0, 0.5, 1, 1.5, 2, 2.5 or 3; default automatic")},
                                     {"cappedW", T("boolean")}, {"cappedN", T("boolean")}, {"cappedE", T("boolean")}, {"cappedS", T("boolean")},
                                     {"capTiles", T("string", "Entry in roof_caps; default the building RoofCap")},
                                     {"slopeTiles", T("string", "Entry in roof_slopes; default the building RoofSlope")},
                                     {"topTiles", T("string", "Entry in roof_tops; default the building RoofTop")},
                                     {"level", T("integer")}}), req({"x", "y", "w", "h", "type"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        Building *b = doc->building();
        const RoofObject::RoofType type = roofTypeParam(stringParam(p, "type"));
        const int w = intParam(p, "w"), h = intParam(p, "h");
        if (w < 1 || h < 1)
            throw Error(InvalidParams, QStringLiteral("w and h must be >= 1"));
        std::unique_ptr<RoofObject> roof(new RoofObject(floor, intParam(p, "x"), intParam(p, "y"), w, h,
                                                        type, RoofObject::InvalidDepth, true, true, true, true));
        roof->setCapTiles(b->roofCapTile());
        roof->setSlopeTiles(b->roofSlopeTile());
        roof->setTopTiles(b->roofTopTile());
        applyRoofParams(roof.get(), p, true);
        const bool valid = roof->isValidPos();
        if (ctx.dryRun) {
            QJsonObject info = roofInfo(floor, roof.get());
            info.remove(L("index"));
            info.insert(L("valid"), valid);
            return dryRunResult(QStringLiteral("add %1 roof").arg(roof->typeToString()), info);
        }
        if (!valid)
            throw Error(OutOfBounds, QStringLiteral("Roof outside the floor"));
        RoofObject *added = roof.release();
        doc->undoStack()->push(new AddObject(doc, floor, floor->objectCount(), added));
        return roofInfo(floor, added);
    });

    s->addMethod(L("roof.edit"), L("Change a roof object (index from object.list): type, size, depth, caps, position and cap/slope/top tiles."), true,
                 schemaObject(props({{"index", T("integer")}, {"level", T("integer")},
                                     {"type", T("string")}, {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"depth", T("number")},
                                     {"cappedW", T("boolean")}, {"cappedN", T("boolean")}, {"cappedE", T("boolean")}, {"cappedS", T("boolean")},
                                     {"capTiles", T("string")}, {"slopeTiles", T("string")}, {"topTiles", T("string")}}),
                              req({"index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const int index = intParam(p, "index");
        if (index < 0 || index >= floor->objectCount())
            throw Error(NotFound, QStringLiteral("No object %1 on level %2").arg(index).arg(floor->level()));
        RoofObject *old = floor->object(index)->asRoof();
        if (!old)
            throw Error(InvalidParams, QStringLiteral("Object %1 is not a roof").arg(index));
        std::unique_ptr<RoofObject> roof(static_cast<RoofObject*>(old->clone()));
        bool typeChanged = false;
        if (p.contains(L("type"))) {
            const RoofObject::RoofType type = roofTypeParam(stringParam(p, "type"));
            typeChanged = type != roof->roofType();
            roof->setType(type);
        }
        roof->setPos(intParam(p, "x", roof->x()), intParam(p, "y", roof->y()));
        applyRoofParams(roof.get(), p, typeChanged);
        const bool valid = roof->isValidPos();
        if (ctx.dryRun) {
            QJsonObject info = roofInfo(floor, roof.get());
            info.insert(L("index"), index);
            info.insert(L("valid"), valid);
            return dryRunResult(QStringLiteral("edit roof %1").arg(index), info);
        }
        if (!valid)
            throw Error(OutOfBounds, QStringLiteral("Roof outside the floor"));
        if (roof->roofType() == old->roofType() && roof->bounds() == old->bounds()
                && roof->depth() == old->depth() && roof->isHalfDepth() == old->isHalfDepth()
                && roof->isCappedW() == old->isCappedW() && roof->isCappedN() == old->isCappedN()
                && roof->isCappedE() == old->isCappedE() && roof->isCappedS() == old->isCappedS()
                && roof->tiles() == old->tiles())
            return roofInfo(floor, old);
        RoofObject *replacement = roof.release();
        doc->undoStack()->push(new RemoveObject(doc, floor, index));
        doc->undoStack()->push(new AddObject(doc, floor, index, replacement));
        return roofInfo(floor, replacement);
    });

    s->addMethod(L("btile.paint"), L("Draw free tiles on a floor layer (Draw Tiles tool): one tile over x,y,w,h, or a list of cells."), true,
                 schemaObject(props({{"layer", T("string", "Floor, FloorOverlay, Walls, Furniture... (btile.list shows the layers)")},
                                     {"tile", T("string", "tileset_index, e.g. fixtures_bathroom_01_0")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer", "default 1")}, {"h", T("integer", "default 1")},
                                     {"cells", T("array", "[{x, y, tile}] instead of x/y/w/h/tile")},
                                     {"level", T("integer")}}), req({"layer"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const QString layer = layerParam(floor, stringParam(p, "layer"));
        const QRect fb = floor->bounds(1, 1);
        QMap<QString, QRegion> byTile;
        if (p.contains(L("cells"))) {
            const QJsonArray cells = p.value(L("cells")).toArray();
            if (cells.isEmpty())
                throw Error(InvalidParams, QStringLiteral("cells is empty"));
            QHash<QString, QString> names;
            for (const QJsonValue &v : cells) {
                const QJsonObject c = v.toObject();
                const QPoint pt(intParam(c, "x"), intParam(c, "y"));
                if (!fb.contains(pt))
                    throw Error(OutOfBounds, QStringLiteral("Cell %1,%2 outside the floor (%3x%4 + edge)").arg(pt.x()).arg(pt.y()).arg(floor->width()).arg(floor->height()));
                const QString raw = stringParam(c, "tile");
                if (!names.contains(raw))
                    names.insert(raw, tileNameParam(raw));
                byTile[names.value(raw)] += QRect(pt, QSize(1, 1));
            }
        } else {
            const QRect r(intParam(p, "x"), intParam(p, "y"), intParam(p, "w", 1), intParam(p, "h", 1));
            if (r.width() < 1 || r.height() < 1 || !fb.contains(r))
                throw Error(OutOfBounds, QStringLiteral("Rect outside the floor (%1x%2 + edge)").arg(floor->width()).arg(floor->height()));
            byTile[tileNameParam(stringParam(p, "tile"))] = QRegion(r);
        }
        int changed = 0;
        for (auto it = byTile.constBegin(); it != byTile.constEnd(); ++it)
            changed += countChanges(floor, layer, it.value(), it.key());
        QJsonObject info;
        info.insert(L("layer"), layer);
        info.insert(L("level"), floor->level());
        info.insert(L("changed"), changed);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("paint %1 cells on %2").arg(changed).arg(layer), info);
        for (auto it = byTile.constBegin(); it != byTile.constEnd(); ++it)
            paintRegion(doc, floor, layer, it.value(), it.key(), "Draw Tiles");
        return info;
    });

    s->addMethod(L("btile.erase"), L("Erase free tiles in x,y,w,h on one layer, or on every layer with layer \"*\"."), true,
                 schemaObject(props({{"layer", T("string", "Layer name or *")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"level", T("integer")}}), req({"layer", "x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const QRect r = rectParam(p);
        if (!floor->bounds(1, 1).contains(r))
            throw Error(OutOfBounds, QStringLiteral("Rect outside the floor (%1x%2 + edge)").arg(floor->width()).arg(floor->height()));
        const QString name = stringParam(p, "layer");
        const QStringList layers = name == QLatin1String("*") ? floor->grimeLayers() : QStringList(layerParam(floor, name));
        int changed = 0;
        for (const QString &layer : layers)
            changed += countChanges(floor, layer, QRegion(r), QString());
        QJsonObject info;
        info.insert(L("erased"), changed);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("erase %1 tiles").arg(changed), info);
        for (const QString &layer : layers)
            paintRegion(doc, floor, layer, QRegion(r), QString(), "Erase Tiles");
        return info;
    });

    s->addMethod(L("btile.list"), L("Free tiles of a floor (all layers or one), optionally in x,y,w,h; also lists the layer names."), false,
                 schemaObject(props({{"layer", T("string")}, {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"level", T("integer")}, {"limit", T("integer", "Default 5000")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        QRect r = floor->bounds(1, 1);
        if (hasRect(p))
            r = rectParam(p) & r;
        const QStringList layers = p.contains(L("layer")) ? QStringList(layerParam(floor, stringParam(p, "layer"))) : floor->grimeLayers();
        const int limit = intParam(p, "limit", 5000);
        QJsonArray tiles;
        bool truncated = false;
        for (const QString &layer : layers) {
            for (int y = r.top(); y <= r.bottom() && !truncated; ++y) {
                for (int x = r.left(); x <= r.right(); ++x) {
                    const QString t = floor->grimeAt(layer, x, y);
                    if (t.isEmpty())
                        continue;
                    if (tiles.size() >= limit) {
                        truncated = true;
                        break;
                    }
                    QJsonObject o;
                    o.insert(L("layer"), layer);
                    o.insert(L("x"), x);
                    o.insert(L("y"), y);
                    o.insert(L("tile"), t);
                    tiles.append(o);
                }
            }
        }
        QJsonObject res;
        res.insert(L("level"), floor->level());
        res.insert(L("layers"), QJsonArray::fromStringList(BuildingMap::layerNames(floor->level())));
        res.insert(L("tiles"), tiles);
        if (truncated)
            res.insert(L("truncated"), true);
        return res;
    });

    s->addMethod(L("grime.paint"), L("Paint grime (Floor Grime / wall grime tiles) over x,y,w,h; empty tile or erase=true erases."), true,
                 schemaObject(props({{"kind", T("string", "floor (FloorGrime layer) or wall (WallGrime layer)")},
                                     {"layer", T("string", "Override the layer, e.g. FloorGrime2 or WallGrime2")},
                                     {"tile", T("string")}, {"erase", T("boolean")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"level", T("integer")}}), req({"x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const QString kind = stringParam(p, "kind", L("floor")).toLower();
        QString layerName;
        if (p.contains(L("layer"))) layerName = stringParam(p, "layer");
        else if (kind == QLatin1String("floor")) layerName = L("FloorGrime");
        else if (kind == QLatin1String("wall")) layerName = L("WallGrime");
        else throw Error(InvalidParams, QStringLiteral("kind must be floor or wall"));
        const QString layer = layerParam(floor, layerName);
        const QRect r = rectParam(p);
        if (!floor->bounds(1, 1).contains(r))
            throw Error(OutOfBounds, QStringLiteral("Rect outside the floor (%1x%2 + edge)").arg(floor->width()).arg(floor->height()));
        const bool erase = boolParam(p, "erase", false) || stringParam(p, "tile", QString()).isEmpty();
        const QString tile = erase ? QString() : tileNameParam(stringParam(p, "tile"));
        const int changed = countChanges(floor, layer, QRegion(r), tile);
        QJsonObject info;
        info.insert(L("layer"), layer);
        info.insert(L("changed"), changed);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("%1 grime on %2 cells").arg(erase ? L("erase") : L("paint")).arg(changed), info);
        paintRegion(doc, floor, layer, QRegion(r), tile, erase ? "Erase Tiles" : "Draw Tiles");
        return info;
    });

    const QJsonObject areaProps = props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                         {"level", T("integer")}, {"allLevels", T("boolean", "Every floor; default only level")},
                                         {"tiles", T("boolean", "Include free tiles; default true")},
                                         {"objects", T("boolean", "Include objects touching the area; default true")}});

    s->addMethod(L("rooms.select"), L("Set the room selection (Select Rooms tool); empty w/h clears it."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        QRegion rgn;
        if (hasRect(p) && intParam(p, "w") > 0 && intParam(p, "h") > 0)
            rgn = QRegion(rectParam(p) & doc->building()->bounds());
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("select rooms"));
        if (rgn != doc->roomSelection())
            doc->undoStack()->push(new ChangeRoomSelection(doc, rgn));
        QJsonObject r;
        r.insert(L("bounds"), rectJson(rgn.boundingRect()));
        return r;
    });

    s->addMethod(L("rooms.copy"), L("Copy rooms, free tiles and objects in an area to the bridge clipboard (default area: the room selection)."), false,
                 schemaObject(areaProps),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QRegion area = areaParam(doc, p);
        copyToClipboard(doc, area, floorsParam(doc, p), floorParam(doc, p)->level(),
                        boolParam(p, "tiles", true), boolParam(p, "objects", true));
        return clipboardInfo();
    });

    s->addMethod(L("rooms.cut"), L("Copy like rooms.copy, then erase the rooms, tiles and objects from the area."), true,
                 schemaObject(areaProps),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QRegion area = areaParam(doc, p);
        const QList<BuildingFloor*> floors = floorsParam(doc, p);
        const bool tiles = boolParam(p, "tiles", true), objects = boolParam(p, "objects", true);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("cut %1 level(s)").arg(floors.size()));
        copyToClipboard(doc, area, floors, floorParam(doc, p)->level(), tiles, objects);
        pushEraseArea(doc, area, floors, tiles, objects);
        return clipboardInfo();
    });

    s->addMethod(L("rooms.paste"), L("Paste the bridge clipboard with its top-left at x,y (rooms: auto reuses matching rooms, new always adds copies)."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"level", T("integer", "Level of the first copied floor")},
                                     {"rooms", T("string", "auto (default), match (by internalName) or new")},
                                     {"clip", T("boolean", "Drop what falls outside the building instead of failing")}}),
                              req({"x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        RoomsClipboard &clip = clipboard();
        if (clip.isEmpty())
            throw Error(InvalidParams, QStringLiteral("The clipboard is empty (rooms.copy or rooms.cut first)"));
        const QPoint target(intParam(p, "x"), intParam(p, "y"));
        const int baseLevel = floorParam(doc, p)->level();
        const QString mode = stringParam(p, "rooms", L("auto")).toLower();
        if (mode != QLatin1String("auto") && mode != QLatin1String("match") && mode != QLatin1String("new"))
            throw Error(InvalidParams, QStringLiteral("rooms must be auto, match or new"));
        const bool clipToBounds = boolParam(p, "clip", false);
        const QRegion dest = clip.region.translated(target);
        if (!clipToBounds && !b->bounds().contains(dest.boundingRect()))
            throw Error(OutOfBounds, QStringLiteral("Paste area %1,%2 %3x%4 is outside the building (%5x%6); pass clip: true")
                        .arg(target.x()).arg(target.y()).arg(clip.size.width()).arg(clip.size.height()).arg(b->width()).arg(b->height()));
        for (const ClipLevel &cl : clip.levels)
            if (!b->floor(baseLevel + cl.relLevel) && !clipToBounds)
                throw Error(OutOfBounds, QStringLiteral("Level %1 does not exist; add floors or pass clip: true").arg(baseLevel + cl.relLevel));

        QVector<Room*> mapped(clip.rooms.size(), nullptr);
        QVector<bool> used(clip.rooms.size(), false);
        for (const ClipLevel &cl : clip.levels) {
            BuildingFloor *floor = b->floor(baseLevel + cl.relLevel);
            if (!floor) continue;
            for (int x = 0; x < cl.rooms.size(); ++x)
                for (int y = 0; y < cl.rooms[x].size(); ++y) {
                    const int idx = cl.rooms[x][y];
                    if (idx >= 0 && floor->bounds().contains(target + QPoint(x, y)))
                        used[idx] = true;
                }
        }
        int added = 0;
        QList<int> toAdd;
        for (int i = 0; i < clip.rooms.size(); ++i) {
            if (!used[i]) continue;
            Room *src = clip.rooms[i];
            if (mode == QLatin1String("auto") && clip.sourceBuilding == b && b->rooms().contains(clip.sources[i])
                    && clip.sources[i]->internalName == src->internalName)
                mapped[i] = clip.sources[i];
            if (!mapped[i] && mode != QLatin1String("new")) {
                for (Room *r : b->rooms())
                    if (r->internalName == src->internalName && (mode == QLatin1String("match") || r->Name == src->Name)) {
                        mapped[i] = r;
                        break;
                    }
            }
            if (!mapped[i])
                toAdd.append(i);
        }
        if (ctx.dryRun) {
            QJsonObject info;
            info.insert(L("roomsAdded"), toAdd.size());
            return dryRunResult(QStringLiteral("paste at %1,%2").arg(target.x()).arg(target.y()), info);
        }
        QUndoStack *undoStack = doc->undoStack();
        for (int i : toAdd) {
            Room *room = new Room(clip.rooms[i]);
            undoStack->push(new AddRoom(doc, b->roomCount(), room));
            mapped[i] = room;
            ++added;
        }
        int objectsAdded = 0, objectsSkipped = 0;
        for (const ClipLevel &cl : clip.levels) {
            BuildingFloor *floor = b->floor(baseLevel + cl.relLevel);
            if (!floor) continue;
            QVector<QVector<Room*> > grid = floor->grid();
            bool changed = false;
            for (int x = 0; x < cl.rooms.size(); ++x)
                for (int y = 0; y < cl.rooms[x].size(); ++y) {
                    const int idx = cl.rooms[x][y];
                    if (idx == -2) continue;
                    const QPoint d = target + QPoint(x, y);
                    if (!floor->bounds().contains(d)) continue;
                    Room *room = idx >= 0 ? mapped[idx] : nullptr;
                    if (grid[d.x()][d.y()] != room) {
                        grid[d.x()][d.y()] = room;
                        changed = true;
                    }
                }
            if (changed)
                undoStack->push(new SwapFloorGrid(doc, floor, grid, "Paste Rooms"));
            const QRegion tileRgn = dest & floor->bounds(1, 1);
            if (!tileRgn.isEmpty()) {
                for (auto it = cl.tiles.constBegin(); it != cl.tiles.constEnd(); ++it)
                    undoStack->push(new PaintFloorTiles(doc, floor, it.key(), tileRgn, target, it.value()->clone(), "Paste Tiles"));
            }
            for (BuildingObject *o : cl.objects) {
                BuildingObject *copy = o->clone();
                copy->setFloor(floor);
                copy->setPos(o->pos() + target);
                if (copy->isValidPos()) {
                    undoStack->push(new AddObject(doc, floor, floor->objectCount(), copy));
                    ++objectsAdded;
                } else {
                    delete copy;
                    ++objectsSkipped;
                }
            }
        }
        QJsonObject r;
        r.insert(L("roomsAdded"), added);
        r.insert(L("objectsAdded"), objectsAdded);
        r.insert(L("objectsSkipped"), objectsSkipped);
        return r;
    });

    s->addMethod(L("rooms.move"), L("Move rooms and free tiles in an area by dx,dy (Select and Move Rooms; objects=true is the Shift drag, allLevels the Ctrl drag)."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"dx", T("integer")}, {"dy", T("integer")},
                                     {"level", T("integer")}, {"allLevels", T("boolean")},
                                     {"objects", T("boolean", "Move objects touching the area too; default false")}}),
                              req({"dx", "dy"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QRegion area = areaParam(doc, p);
        const QPoint offset(intParam(p, "dx"), intParam(p, "dy"));
        const bool objectsToo = boolParam(p, "objects", false);
        const QList<BuildingFloor*> floors = floorsParam(doc, p);
        if (offset.isNull())
            return ok();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("move area by %1,%2").arg(offset.x()).arg(offset.y()));
        QUndoStack *undoStack = doc->undoStack();
        int objectsMoved = 0, objectsRemoved = 0;
        for (BuildingFloor *floor : floors) {
            QVector<QVector<Room*> > grid = floor->grid();
            QRect floorBounds = floor->bounds();
            for (QRect src : area) {
                src &= floorBounds;
                for (int x = src.left(); x <= src.right(); x++)
                    for (int y = src.top(); y <= src.bottom(); y++)
                        grid[x][y] = nullptr;
            }
            for (QRect src : area) {
                src &= floorBounds;
                for (int x = src.left(); x <= src.right(); x++)
                    for (int y = src.top(); y <= src.bottom(); y++) {
                        const QPoint d = QPoint(x, y) + offset;
                        if (floorBounds.contains(d))
                            grid[d.x()][d.y()] = floor->grid()[x][y];
                    }
            }
            undoStack->push(new SwapFloorGrid(doc, floor, grid, "Move Rooms"));

            QMap<QString,FloorTileGrid*> grime = floor->grimeClone();
            floorBounds = floor->bounds(1, 1);
            for (QRect src : area) {
                src &= floorBounds;
                for (int x = src.left(); x <= src.right(); x++)
                    for (int y = src.top(); y <= src.bottom(); y++)
                        for (FloorTileGrid *stg : grime)
                            stg->replace(x, y, QString());
            }
            for (QRect src : area) {
                src &= floorBounds;
                for (int x = src.left(); x <= src.right(); x++)
                    for (int y = src.top(); y <= src.bottom(); y++) {
                        const QPoint d = QPoint(x, y) + offset;
                        if (floorBounds.contains(d))
                            for (auto it = grime.begin(); it != grime.end(); ++it)
                                it.value()->replace(d.x(), d.y(), floor->grimeAt(it.key(), x, y));
                    }
            }
            undoStack->push(new SwapFloorGrime(doc, floor, grime, "Move Tiles", true));

            if (objectsToo) {
                const QList<BuildingObject*> objects = floor->objects();
                for (BuildingObject *object : objects) {
                    if (!area.intersects(object->bounds()))
                        continue;
                    if (object->isValidPos(offset)) {
                        undoStack->push(new MoveObject(doc, object, object->pos() + offset));
                        ++objectsMoved;
                    } else {
                        undoStack->push(new RemoveObject(doc, object->floor(), object->index()));
                        ++objectsRemoved;
                    }
                }
            }
        }
        if (!hasRect(p))
            undoStack->push(new ChangeRoomSelection(doc, area.translated(offset)));
        QJsonObject r;
        r.insert(L("objectsMoved"), objectsMoved);
        r.insert(L("objectsRemoved"), objectsRemoved);
        return r;
    });

    s->addMethod(L("template.apply"), L("Apply a template to the open building: its building tiles and its rooms (merge updates rooms with the same internalName, add only adds missing ones, tiles skips rooms)."), true,
                 schemaObject(props({{"name", T("string")}, {"rooms", T("string", "merge (default), add or tiles")}}), req({"name"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QString name = stringParam(p, "name");
        BuildingTemplate *tmpl = nullptr;
        for (BuildingTemplate *t : BuildingTemplates::instance()->templates())
            if (t->name() == name)
                tmpl = t;
        if (!tmpl)
            throw Error(NotFound, QStringLiteral("Template '%1' not found (see template.list)").arg(name));
        const QString mode = stringParam(p, "rooms", L("merge")).toLower();
        if (mode != QLatin1String("merge") && mode != QLatin1String("add") && mode != QLatin1String("tiles"))
            throw Error(InvalidParams, QStringLiteral("rooms must be merge, add or tiles"));
        int tilesChanged = 0;
        for (int e = 0; e < Building::TileCount && e < tmpl->tiles().size(); ++e)
            if (tmpl->tile(e) && tmpl->tile(e) != b->tile(e))
                ++tilesChanged;
        QList<Room*> toAdd;
        QList<QPair<Room*, Room*> > toChange;
        if (mode != QLatin1String("tiles")) {
            for (Room *tr : tmpl->rooms()) {
                Room *existing = nullptr;
                for (Room *r : b->rooms())
                    if (r->internalName == tr->internalName)
                        existing = r;
                if (!existing)
                    toAdd.append(tr);
                else if (mode == QLatin1String("merge") && Room(existing) != *tr)
                    toChange.append(qMakePair(existing, tr));
            }
        }
        QJsonObject info;
        info.insert(L("tilesChanged"), tilesChanged);
        info.insert(L("roomsAdded"), toAdd.size());
        info.insert(L("roomsChanged"), toChange.size());
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("apply template %1").arg(name), info);
        for (int e = 0; e < Building::TileCount && e < tmpl->tiles().size(); ++e)
            if (tmpl->tile(e))
                pushBuildingTile(doc, e, tmpl->tile(e));
        for (const auto &c : toChange)
            doc->undoStack()->push(new ChangeRoom(doc, c.first, c.second, ChangeRoom::Change::Tile, 0));
        for (Room *tr : toAdd)
            doc->undoStack()->push(new AddRoom(doc, b->roomCount(), new Room(tr)));
        QList<BuildingTileEntry*> usedTiles = b->usedTiles();
        for (BuildingTileEntry *e : tmpl->usedTiles())
            if (!usedTiles.contains(e))
                usedTiles.append(e);
        if (usedTiles != b->usedTiles())
            doc->undoStack()->push(new ChangeUsedTiles(doc, usedTiles));
        QList<FurnitureTiles*> usedFurniture = b->usedFurniture();
        for (FurnitureTiles *f : tmpl->usedFurniture())
            if (!usedFurniture.contains(f))
                usedFurniture.append(f);
        if (usedFurniture != b->usedFurniture())
            doc->undoStack()->push(new ChangeUsedFurniture(doc, usedFurniture));
        return info;
    });

    s->addMethod(L("template.fromBuilding"), L("Create a template from the open building's tiles and rooms (Template From Building) and save the templates file."), true,
                 schemaObject(props({{"name", T("string")},
                                     {"overwrite", T("boolean", "Replace a template with the same name; default false")},
                                     {"save", T("boolean", "Write BuildingTemplates.txt; default true")}}), req({"name"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QString name = stringParam(p, "name").trimmed();
        if (name.isEmpty())
            throw Error(InvalidParams, QStringLiteral("name cannot be empty"));
        BuildingTemplates *templates = BuildingTemplates::instance();
        int existing = -1;
        for (int i = 0; i < templates->templateCount(); ++i)
            if (templates->templateAt(i)->name() == name)
                existing = i;
        const bool overwrite = boolParam(p, "overwrite", false);
        if (existing >= 0 && !overwrite)
            throw Error(InvalidParams, QStringLiteral("Template '%1' already exists; pass overwrite: true").arg(name));
        if (ctx.dryRun)
            return dryRunResult(existing >= 0 ? QStringLiteral("replace template %1").arg(name) : QStringLiteral("add template %1").arg(name));
        BuildingTemplate *btemplate = new BuildingTemplate;
        btemplate->setName(name);
        btemplate->setTiles(b->tiles());
        for (Room *room : b->rooms())
            btemplate->addRoom(new Room(room));
        btemplate->setUsedTiles(b->usedTiles());
        btemplate->setUsedFurniture(b->usedFurniture());
        if (existing >= 0) {
            QList<BuildingTemplate*> copies;
            for (int i = 0; i < templates->templateCount(); ++i)
                copies += (i == existing) ? btemplate : new BuildingTemplate(templates->templateAt(i));
            templates->replaceTemplates(copies);
            qDeleteAll(copies);
        } else {
            templates->addTemplate(btemplate);
        }
        QJsonObject r;
        r.insert(L("name"), name);
        r.insert(L("rooms"), b->roomCount());
        if (boolParam(p, "save", true)) {
            QString dialog;
            runWithoutDialogs([&]() { templates->writeTxt(BuildingEditorWindow::instance()); }, &dialog);
            if (!dialog.isEmpty())
                throw Error(InternalError, QStringLiteral("Template added but not saved: %1").arg(templates->errorString()));
            r.insert(L("path"), QDir::toNativeSeparators(templates->txtPath()));
        }
        return r;
    });

    s->addMethod(L("template.save"), L("Write the templates to BuildingTemplates.txt, or export them to path."), false,
                 schemaObject(props({{"path", T("string", "Export file; default the editor's BuildingTemplates.txt")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingTemplates *templates = BuildingTemplates::instance();
        const QString path = p.value(L("path")).toString();
        const QString target = path.isEmpty() ? templates->txtPath() : QFileInfo(path).absoluteFilePath();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("write %1 templates to %2").arg(templates->templateCount()).arg(target));
        if (path.isEmpty()) {
            QString dialog;
            runWithoutDialogs([&]() { templates->writeTxt(BuildingEditorWindow::instance()); }, &dialog);
            if (!dialog.isEmpty())
                throw Error(InternalError, templates->errorString());
        } else {
            QDir().mkpath(QFileInfo(target).absolutePath());
            if (!templates->exportTemplates(target, templates->templates()))
                throw Error(InternalError, templates->errorString());
        }
        QJsonObject r;
        r.insert(L("path"), QDir::toNativeSeparators(target));
        r.insert(L("templates"), templates->templateCount());
        return r;
    });

    s->addMethod(L("building.exportTmx"), L("Export the open building as a .tmx map (Export TMX), no dialog."), false,
                 schemaObject(props({{"path", T("string", "Output .tmx file")}}), req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        QString path = QFileInfo(stringParam(p, "path")).absoluteFilePath();
        if (!path.endsWith(QLatin1String(".tmx"), Qt::CaseInsensitive))
            throw Error(InvalidParams, QStringLiteral("path must end with .tmx"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("export %1").arg(QDir::toNativeSeparators(path)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        bool exported = false;
        QString dialog;
        runWithoutDialogs([&]() { exported = BuildingTMX::instance()->exportTMX(doc->building(), path); }, &dialog);
        if (!exported)
            throw Error(InternalError, BuildingTMX::instance()->errorString().isEmpty() ? dialog : BuildingTMX::instance()->errorString());
        QJsonObject r;
        r.insert(L("path"), QDir::toNativeSeparators(path));
        return r;
    });

    s->addMethod(L("building.exportBinary"), L("Export the open building as a new binary .pzby (Export New Binary), no dialog. Returns the basements.lua line when it has one."), false,
                 schemaObject(props({{"dir", T("string", "Output folder; default the folder of the .tbx")},
                                     {"name", T("string", "Base name; default the .tbx name (a ba_ prefix marks a basement access building)")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QFileInfo tbx(doc->fileName());
        QString dir = p.value(L("dir")).toString();
        if (dir.isEmpty()) {
            if (doc->fileName().isEmpty())
                throw Error(InvalidParams, QStringLiteral("This building has no file yet; pass dir"));
            dir = tbx.absolutePath();
        }
        dir = QFileInfo(dir).absoluteFilePath();
        QString name = p.value(L("name")).toString();
        if (name.isEmpty())
            name = doc->fileName().isEmpty() ? L("building") : tbx.completeBaseName();
        if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')))
            throw Error(InvalidParams, QStringLiteral("name must be a file name, not a path"));
        const QString output = QDir(dir).filePath(name + L(".pzby"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("export %1").arg(QDir::toNativeSeparators(output)));
        if (!QDir().mkpath(dir))
            throw Error(InternalError, QStringLiteral("Cannot create %1").arg(dir));
        QTemporaryDir tmp;
        if (!tmp.isValid())
            throw Error(InternalError, QStringLiteral("Cannot create a temporary folder"));
        const QString source = tmp.filePath(name + L(".tbx"));
        BuildingWriter writer;
        if (!writer.write(doc->building(), source))
            throw Error(InternalError, writer.errorString());
        BasementExportRequest request;
        request.sourceFile = source;
        request.outputDirectory = dir;
        request.stairTiles = BasementExporter::staircaseTiles(*getTileDefWatcher());
        const BasementExportResult result = BasementExporter::exportFile(request);
        if (!result.written)
            throw Error(InternalError, result.error);
        QJsonObject r;
        r.insert(L("path"), QDir::toNativeSeparators(result.outputFile));
        r.insert(L("luaCode"), result.luaCode);
        return r;
    });

    s->addMethod(L("check.building"), L("Gap Check and validation: rooms without floor tiles, missing walls, bad objects, unlit rooms, unused rooms, missing tilesets."), false,
                 schemaObject(props({{"walls", T("boolean", "Check wall gaps around rooms; default true")},
                                     {"limit", T("integer", "Max issues listed; default 500")},
                                     {"gapBackground", T("boolean", "Also turn the view's Gap Check Background on/off")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Issues issues;
        issues.limit = intParam(p, "limit", 500);
        checkBuilding(doc->building(), issues, boolParam(p, "walls", true));
        if (p.contains(L("gapBackground")))
            BuildingPreferences::instance()->setGapCheckBackground(boolParam(p, "gapBackground", true));
        QJsonObject r;
        r.insert(L("ok"), issues.errors == 0);
        r.insert(L("errors"), issues.errors);
        r.insert(L("warnings"), issues.warnings);
        r.insert(L("infos"), issues.infos);
        r.insert(L("issues"), issues.list);
        if (issues.truncated)
            r.insert(L("truncated"), true);
        return r;
    });

    s->addMethod(L("building.unlitRooms"), L("Rooms (per floor and connected part) without a light switch, like Highlight Unlit Rooms."), false,
                 schemaObject(props({{"highlight", T("boolean", "Also turn Highlight Unlit Rooms on/off in the view")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const QJsonArray rooms = unlitRooms(doc->building());
        if (p.contains(L("highlight")))
            BuildingPreferences::instance()->setHighlightUnlitRooms(boolParam(p, "highlight", true));
        QJsonObject r;
        r.insert(L("unlit"), rooms);
        r.insert(L("count"), rooms.size());
        return r;
    });

    // ---- documents
    s->addMethod(L("doc.activate"), L("Switch to an open building by index (from doc.list) or path."), false,
                 schemaObject(props({{"index", T("integer", "Position in doc.list")},
                                     {"path", T("string", "Path of an open .tbx")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocumentMgr *mgr = BuildingDocumentMgr::instance();
        int index = -1;
        if (p.contains(L("index"))) {
            index = intParam(p, "index");
            if (index < 0 || index >= mgr->documentCount())
                throw Error(OutOfBounds, QStringLiteral("index must be 0..%1").arg(mgr->documentCount() - 1));
        } else if (p.contains(L("path"))) {
            index = mgr->findDocument(QFileInfo(stringParam(p, "path")).absoluteFilePath());
            if (index < 0)
                throw Error(NotFound, QStringLiteral("That building is not open"));
        } else {
            throw Error(InvalidParams, QStringLiteral("Pass index or path"));
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("activate"), docEntry(mgr->documentAt(index), index));
        mgr->setCurrentDocument(index);
        return docEntry(mgr->documentAt(index), index);
    });

    s->addMethod(L("doc.close"), L("Close the active building. Refuses unsaved changes unless force."), false,
                 schemaObject(props({{"force", T("boolean", "Close even with unsaved changes (they are lost)")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingDocumentMgr *mgr = BuildingDocumentMgr::instance();
        if (doc->isModified() && !boolParam(p, "force", false))
            throw Error(Busy, QStringLiteral("Unsaved changes; save first or pass force"));
        const QString path = QDir::toNativeSeparators(doc->fileName());
        if (ctx.dryRun) {
            QJsonObject extra;
            extra.insert(L("path"), path);
            return dryRunResult(QStringLiteral("close"), extra);
        }
        const int index = mgr->indexOf(doc);
        QString dialog;
        runWithoutDialogs([&]() { mgr->closeDocument(index); }, &dialog);
        QJsonObject r;
        r.insert(L("closed"), path);
        r.insert(L("docCount"), mgr->documentCount());
        if (BuildingDocument *cur = mgr->currentDocument())
            r.insert(L("active"), QDir::toNativeSeparators(cur->fileName()));
        if (!dialog.isEmpty())
            r.insert(L("closedDialog"), dialog);
        return r;
    });

    // ---- view
    s->addMethod(L("view.center"), L("Center the building views on a tile (optionally on another floor)."), false,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")},
                                     {"level", T("integer", "Floor to show; default the current one")}}), req({"x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        requireViews(doc);
        const QPoint tile(intParam(p, "x"), intParam(p, "y"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("center"));
        if (floor != doc->currentFloor()) {
            doc->setSelectedObjects(QSet<BuildingObject*>());
            doc->setCurrentFloor(floor);
        }
        centerViews(doc, tile, floor->level());
        QJsonObject r = ok();
        r.insert(L("level"), floor->level());
        return r;
    });

    s->addMethod(L("view.follow"), L("Views follow each edit (default on). Returns the current setting."), false,
                 schemaObject(props({{"enabled", T("boolean", "Omit to just read")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        if (p.contains(L("enabled")) && !ctx.dryRun)
            gFollowEdits = p.value(L("enabled")).toBool();
        QJsonObject r;
        r.insert(L("enabled"), gFollowEdits);
        return r;
    });
    QObject::connect(s, &Server::edited, s, [](const QRect &rect, int level) {
        if (!gFollowEdits || !rect.isValid())
            return;
        BuildingDocument *doc = BuildingDocumentMgr::instance()->currentDocument();
        if (!doc)
            return;
        if (level < 0 || level >= doc->building()->floorCount())
            level = doc->currentLevel();
        centerViews(doc, rect.center(), level);
    });

    s->addMethod(L("view.level"), L("Show a floor (current level), like Up/Down Level."), false,
                 schemaObject(props({{"level", T("integer")}}), req({"level"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        if (!ctx.dryRun && floor != doc->currentFloor()) {
            doc->setSelectedObjects(QSet<BuildingObject*>());
            doc->setCurrentFloor(floor);
        }
        QJsonObject r = ctx.dryRun ? dryRunResult(QStringLiteral("level")) : ok();
        r.insert(L("level"), floor->level());
        r.insert(L("floors"), doc->building()->floorCount());
        return r;
    });

    s->addMethod(L("view.zoom"), L("Set the zoom scale of the building views (1 = 100%)."), false,
                 schemaObject(props({{"scale", T("number")}}), req({"scale"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        const double scale = p.value(L("scale")).toDouble(0);
        if (scale <= 0)
            throw Error(InvalidParams, QStringLiteral("scale must be > 0"));
        const QList<ViewRef> views = requireViews(doc);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("zoom"));
        for (const ViewRef &v : views)
            v.zoomable->setScale(scale);
        QJsonObject r = ok();
        r.insert(L("scale"), views.first().zoomable->scale());
        r.insert(L("views"), views.size());
        return r;
    });
}

} // namespace BuildingEditor
