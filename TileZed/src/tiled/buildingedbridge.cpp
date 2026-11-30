#include "buildingedbridge.h"
#include "buildingedbridge2.h"

#include "pzbridgedock.h"
#include "pzbridgeserver.h"
#include "pathsbridge.h"
#include "tilesreloadbridge.h"
#include "buildingedbridge_more.h"

#include "BuildingEditor/buildingdocument.h"
#include "BuildingEditor/buildingdocumentmgr.h"
#include "BuildingEditor/buildingeditorwindow.h"
#include "BuildingEditor/building.h"
#include "BuildingEditor/buildingfloor.h"
#include "BuildingEditor/buildingmap.h"
#include "BuildingEditor/buildingobjects.h"
#include "BuildingEditor/buildingtemplates.h"
#include "BuildingEditor/buildingtiles.h"
#include "BuildingEditor/buildingundoredo.h"
#include "BuildingEditor/furnituregroups.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QTimer>
#include <QColor>
#include <QUndoStack>

using namespace BuildingEditor;
using namespace PzBridge;

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

BuildingEditorWindow *gWindow = nullptr;

BuildingDocumentMgr *docs() { return BuildingDocumentMgr::instance(); }

BuildingDocument *requireDoc()
{
    BuildingDocument *doc = docs()->currentDocument();
    if (!doc)
        throw Error(NoDocument, QStringLiteral("No building is open in BuildingEd"));
    return doc;
}

QJsonObject docInfo(BuildingDocument *doc)
{
    QJsonObject o;
    o.insert(L("path"), QDir::toNativeSeparators(doc->fileName()));
    o.insert(L("modified"), doc->isModified());
    o.insert(L("active"), doc == docs()->currentDocument());
    return o;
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

QJsonValue dryRunResult(const QString &what)
{
    QJsonObject r;
    r.insert(L("dryRun"), true);
    r.insert(L("would"), what);
    return r;
}

BuildingFloor *floorParam(BuildingDocument *doc, const QJsonObject &p)
{
    Building *b = doc->building();
    if (!p.contains(L("level")))
        return doc->currentFloor();
    const int level = intParam(p, "level");
    if (level < 0 || level >= b->floorCount())
        throw Error(OutOfBounds, QStringLiteral("Level %1 does not exist (floors: %2)").arg(level).arg(b->floorCount()));
    return b->floor(level);
}

BuildingObject::Direction dirParam(const QJsonObject &p, const char *key = "dir")
{
    const QString d = stringParam(p, key).toUpper();
    if (d == QLatin1String("N")) return BuildingObject::N;
    if (d == QLatin1String("S")) return BuildingObject::S;
    if (d == QLatin1String("E")) return BuildingObject::E;
    if (d == QLatin1String("W")) return BuildingObject::W;
    throw Error(InvalidParams, QStringLiteral("dir must be N, S, E or W"));
}

QString dirName(BuildingObject::Direction d)
{
    switch (d) {
    case BuildingObject::N: return L("N");
    case BuildingObject::S: return L("S");
    case BuildingObject::E: return L("E");
    case BuildingObject::W: return L("W");
    default: return L("?");
    }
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

// Finds a tile entry in a category by the name of its display tile, or by
// "#<index>" (position in tiles.list). Empty name = the "none" entry.
BuildingTileEntry *entryParam(const QString &categoryName, const QString &tileName)
{
    BuildingTileCategory *cat = BuildingTilesMgr::instance()->category(categoryName);
    if (!cat)
        throw Error(NotFound, QStringLiteral("Unknown tile category '%1' (see tiles.categories)").arg(categoryName));
    if (tileName.isEmpty())
        return cat->noneTileEntry();
    if (tileName.startsWith(QLatin1Char('#'))) {
        bool okNum = false;
        const int i = tileName.mid(1).toInt(&okNum);
        if (!okNum || i < 0 || i >= cat->entryCount())
            throw Error(NotFound, QStringLiteral("No entry %1 in %2").arg(tileName, categoryName));
        return cat->entry(i);
    }
    for (BuildingTileEntry *e : cat->entries())
        if (entryName(e) == tileName)
            return e;
    throw Error(NotFound, QStringLiteral("No entry '%1' in category %2 (see tiles.list)").arg(tileName, categoryName));
}

QJsonObject roomInfo(Building *b, Room *r)
{
    QJsonObject o;
    o.insert(L("index"), b->indexOf(r));
    o.insert(L("name"), r->Name);
    o.insert(L("internalName"), r->internalName);
    o.insert(L("color"), QColor(r->Color).name());
    o.insert(L("interiorWall"), entryName(r->tile(Room::InteriorWall)));
    o.insert(L("floor"), entryName(r->tile(Room::Floor)));
    return o;
}

QJsonObject objectInfo(BuildingFloor *floor, BuildingObject *o)
{
    QJsonObject j;
    QString type = L("object");
    if (o->asDoor()) type = L("door");
    else if (o->asWindow()) type = L("window");
    else if (o->asStairs()) type = L("stairs");
    else if (o->asFurniture()) type = L("furniture");
    else if (o->asRoof()) type = L("roof");
    else if (o->asWall()) type = L("wall");
    j.insert(L("index"), floor->indexOf(o));
    j.insert(L("type"), type);
    j.insert(L("x"), o->x());
    j.insert(L("y"), o->y());
    j.insert(L("dir"), dirName(o->dir()));
    j.insert(L("level"), floor->level());
    return j;
}

void pushAdd(BuildingDocument *doc, BuildingFloor *floor, BuildingObject *object)
{
    if (!object->isValidPos()) {
        delete object;
        throw Error(OutOfBounds, QStringLiteral("Invalid position for this object"));
    }
    doc->undoStack()->push(new AddObject(doc, floor, floor->objectCount(), object));
}

QRgb roomColor(int n)
{
    return QColor::fromHsv((n * 67) % 360, 140, 230).rgb();
}

void registerMethods(Server *s)
{
    s->addMethod(L("doc.list"), L("Open buildings."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        for (BuildingDocument *doc : docs()->documents())
            list.append(docInfo(doc));
        QJsonObject r;
        r.insert(L("docs"), list);
        return r;
    });

    QJsonObject pathProps;
    pathProps.insert(L("path"), schemaType("string"));
    s->addMethod(L("doc.open"), L("Open a .tbx building."), false,
                 schemaObject(pathProps, QStringList() << L("path")),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const QString path = QFileInfo(stringParam(p, "path")).absoluteFilePath();
        if (!QFileInfo::exists(path))
            throw Error(NotFound, QStringLiteral("File not found: %1").arg(path));
        QString dialog;
        QTimer guard;
        guard.setInterval(50);
        QObject::connect(&guard, &QTimer::timeout, [&dialog]() {
            if (QWidget *modal = QApplication::activeModalWidget()) {
                dialog = modal->windowTitle();
                modal->close();
            }
        });
        guard.start();
        const bool opened = gWindow->openFile(path);
        guard.stop();
        if (!opened || !docs()->currentDocument())
            throw Error(InternalError, QStringLiteral("Could not open %1 %2").arg(path, dialog));
        return docInfo(docs()->currentDocument());
    });

    s->addMethod(L("doc.save"), L("Save the active building, optionally to a new path."), false,
                 schemaObject(pathProps),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        QString path = p.value(L("path")).toString();
        if (path.isEmpty())
            path = doc->fileName();
        if (path.isEmpty())
            throw Error(InvalidParams, QStringLiteral("This building has no file yet; pass path"));
        path = QFileInfo(path).absoluteFilePath();
        QString error;
        if (!doc->write(path, error))
            throw Error(InternalError, error);
        QJsonObject r;
        r.insert(L("path"), QDir::toNativeSeparators(path));
        return r;
    });
    // ---- building
    s->addMethod(L("building.new"), L("Create a new building (one floor)."), false,
                 schemaObject(props({{"width", T("integer")}, {"height", T("integer")},
                                     {"template", T("string", "Template name from template.list; default the first")},
                                     {"path", T("string", "Save here right away")}}), req({"width", "height"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const int w = intParam(p, "width"), h = intParam(p, "height");
        if (w < 1 || h < 1 || w > MAX_BUILDING_DIMENSION || h > MAX_BUILDING_DIMENSION)
            throw Error(InvalidParams, QStringLiteral("Size must be 1..%1").arg(MAX_BUILDING_DIMENSION));
        BuildingTemplate *tmpl = nullptr;
        const QString tname = p.value(L("template")).toString();
        for (BuildingTemplate *t : BuildingTemplates::instance()->templates()) {
            if (tname.isEmpty() || t->name() == tname) {
                tmpl = t;
                break;
            }
        }
        if (!tname.isEmpty() && !tmpl)
            throw Error(NotFound, QStringLiteral("Template '%1' not found").arg(tname));
        Building *building = new Building(w, h, tmpl);
        building->insertFloor(0, new BuildingFloor(building, 0));
        BuildingDocument *doc = new BuildingDocument(building, QString());
        const QStringList missing = BuildingMap::loadNeededTilesets(building);
        docs()->addDocument(doc);
        const QString path = p.value(L("path")).toString();
        if (!path.isEmpty()) {
            QString error;
            QDir().mkpath(QFileInfo(path).absolutePath());
            if (!doc->write(QFileInfo(path).absoluteFilePath(), error))
                throw Error(InternalError, error);
        }
        QJsonObject r = docInfo(doc);
        if (!missing.isEmpty())
            r.insert(L("missingTilesets"), QJsonArray::fromStringList(missing));
        return r;
    });

    s->addMethod(L("building.info"), L("Size, floors, rooms and building tiles."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        QJsonObject r = docInfo(doc);
        r.insert(L("width"), b->width());
        r.insert(L("height"), b->height());
        r.insert(L("floors"), b->floorCount());
        r.insert(L("currentLevel"), doc->currentFloor() ? doc->currentFloor()->level() : 0);
        QJsonArray rooms;
        for (Room *room : b->rooms())
            rooms.append(roomInfo(b, room));
        r.insert(L("rooms"), rooms);
        QJsonObject tiles;
        for (int i = 0; i < Building::TileCount; ++i)
            tiles.insert(b->enumToString(i), entryName(b->tile(i)));
        r.insert(L("tiles"), tiles);
        return r;
    });

    s->addMethod(L("building.setTile"), L("Set a building-wide tile: ExteriorWall, ExteriorWallTrim, Door, DoorFrame, Window, Curtains, Shutters, Stairs, RoofCap, RoofSlope, RoofTop, GrimeWall."), true,
                 schemaObject(props({{"slot", T("string")}, {"tile", T("string", "Display tile name or #index from tiles.list")}}), req({"slot", "tile"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QString slot = stringParam(p, "slot");
        int e = -1;
        for (int i = 0; i < Building::TileCount; ++i)
            if (b->enumToString(i).compare(slot, Qt::CaseInsensitive) == 0)
                e = i;
        if (e < 0)
            throw Error(InvalidParams, QStringLiteral("Unknown slot '%1'").arg(slot));
        BuildingTileCategory *cat = BuildingTilesMgr::instance()->category(b->categoryEnum(e));
        if (!cat)
            throw Error(InternalError, QStringLiteral("No category for slot"));
        BuildingTileEntry *entry = entryParam(cat->name(), stringParam(p, "tile"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("set %1").arg(slot));
        doc->undoStack()->push(new ChangeBuildingTile(doc, e, entry, false));
        return ok();
    });

    // ---- tiles catalogue
    s->addMethod(L("tiles.categories"), L("Building tile categories."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
        for (int i = 0; i < mgr->categoryCount(); ++i) {
            BuildingTileCategory *c = mgr->category(i);
            QJsonObject o;
            o.insert(L("name"), c->name());
            o.insert(L("label"), c->label());
            o.insert(L("entries"), c->entryCount());
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("categories"), list);
        return r;
    });
    s->addMethod(L("tiles.list"), L("Entries of one tile category (use the name or #index in other calls)."), false,
                 schemaObject(props({{"category", T("string")}}), req({"category"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingTileCategory *cat = BuildingTilesMgr::instance()->category(stringParam(p, "category"));
        if (!cat)
            throw Error(NotFound, QStringLiteral("Unknown category"));
        QJsonArray list;
        for (int i = 0; i < cat->entryCount(); ++i) {
            QJsonObject o;
            o.insert(L("index"), i);
            o.insert(L("tile"), entryName(cat->entry(i)));
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("entries"), list);
        return r;
    });

    // ---- floors
    s->addMethod(L("floor.add"), L("Add a floor on top (or at index)."), true,
                 schemaObject(props({{"index", T("integer", "Default: above the top floor")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const int index = intParam(p, "index", b->floorCount());
        if (index < 0 || index > b->floorCount() || b->floorCount() >= MAX_BUILDING_FLOORS)
            throw Error(OutOfBounds, QStringLiteral("Invalid floor index"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("insert floor %1").arg(index));
        doc->undoStack()->push(new InsertFloor(doc, index, new BuildingFloor(b, index)));
        doc->setCurrentFloor(b->floor(index));
        QJsonObject r;
        r.insert(L("level"), index);
        r.insert(L("floors"), b->floorCount());
        return r;
    });
    s->addMethod(L("floor.select"), L("Show and edit a floor."), false,
                 schemaObject(props({{"level", T("integer")}}), req({"level"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        doc->setCurrentFloor(floorParam(doc, p));
        return ok();
    });

    // ---- rooms
    s->addMethod(L("room.list"), L("Rooms of the building."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        QJsonArray list;
        for (Room *room : doc->building()->rooms())
            list.append(roomInfo(doc->building(), room));
        QJsonObject r;
        r.insert(L("rooms"), list);
        return r;
    });

    s->addMethod(L("room.create"), L("Create a room type (name used by the game, e.g. kitchen, bedroom, bathroom, livingroom)."), true,
                 schemaObject(props({{"name", T("string", "Display name")},
                                     {"internalName", T("string", "Game room name, e.g. kitchen")},
                                     {"interiorWall", T("string", "Entry in category interior_walls (tiles.list)")},
                                     {"floor", T("string", "Entry in category floors")},
                                     {"color", T("string", "#rrggbb, for the editor only")}}), req({"internalName"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        const QString internalName = stringParam(p, "internalName");
        BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
        Room *room = new Room;
        room->internalName = internalName;
        room->Name = stringParam(p, "name", internalName);
        const QString color = p.value(L("color")).toString();
        room->Color = color.isEmpty() ? roomColor(b->roomCount()) : QColor(color).rgb();
        room->setTile(Room::InteriorWall, mgr->defaultInteriorWall());
        room->setTile(Room::InteriorWallTrim, mgr->defaultInteriorWallTrim());
        room->setTile(Room::Floor, mgr->defaultFloorTile());
        room->setTile(Room::Ceiling, mgr->defaultCeilingTile());
        try {
            if (p.contains(L("interiorWall")))
                room->setTile(Room::InteriorWall, entryParam(mgr->catIWalls()->name(), stringParam(p, "interiorWall")));
            if (p.contains(L("floor")))
                room->setTile(Room::Floor, entryParam(mgr->catFloors()->name(), stringParam(p, "floor")));
        } catch (...) {
            delete room;
            throw;
        }
        if (ctx.dryRun) {
            delete room;
            return dryRunResult(QStringLiteral("create room %1").arg(internalName));
        }
        doc->undoStack()->push(new AddRoom(doc, b->roomCount(), room));
        return roomInfo(b, room);
    });

    s->addMethod(L("room.setTile"), L("Change a room tile: InteriorWall, InteriorWallTrim, Floor, GrimeFloor, GrimeWall, Ceiling."), true,
                 schemaObject(props({{"room", T("string", "Index, name or internalName")}, {"slot", T("string")}, {"tile", T("string")}}),
                              req({"room", "slot", "tile"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Room *room = roomParam(doc, p);
        const QString slot = stringParam(p, "slot");
        int e = -1;
        for (int i = 0; i < Room::TileCount; ++i)
            if (Room::enumToString(i).compare(slot, Qt::CaseInsensitive) == 0)
                e = i;
        if (e < 0)
            throw Error(InvalidParams, QStringLiteral("Unknown room slot '%1'").arg(slot));
        BuildingTileCategory *cat = BuildingTilesMgr::instance()->category(Room::categoryEnum(e));
        BuildingTileEntry *entry = entryParam(cat->name(), stringParam(p, "tile"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("set room %1 %2").arg(room->internalName, slot));
        doc->undoStack()->push(new ChangeRoomTile(doc, room, e, entry, false));
        return ok();
    });

    s->addMethod(L("room.paint"), L("Paint a room over a rectangle of the floor grid (room empty = erase)."), true,
                 schemaObject(props({{"room", T("string", "Index, name or internalName; empty string erases")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"level", T("integer")}}), req({"room", "x", "y", "w", "h"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const bool erase = p.value(L("room")).isString() && p.value(L("room")).toString().isEmpty();
        Room *room = erase ? nullptr : roomParam(doc, p);
        const QRect r(intParam(p, "x"), intParam(p, "y"), intParam(p, "w"), intParam(p, "h"));
        if (r.width() < 1 || r.height() < 1 || !doc->building()->bounds().contains(r))
            throw Error(OutOfBounds, QStringLiteral("Rect outside the building (%1x%2)")
                        .arg(doc->building()->width()).arg(doc->building()->height()));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("paint room"));
        QVector<QVector<Room*> > grid = floor->grid();
        for (int x = r.left(); x <= r.right(); ++x)
            for (int y = r.top(); y <= r.bottom(); ++y)
                grid[x][y] = room;
        doc->undoStack()->push(new SwapFloorGrid(doc, floor, grid, erase ? "Erase Rooms" : "Draw Room"));
        return ok();
    });

    // ---- objects
    const QJsonObject posProps = props({{"x", T("integer")}, {"y", T("integer")}, {"dir", T("string", "N, S, E or W (wall side)")},
                                        {"level", T("integer")}, {"tile", T("string", "Optional entry name; default the building tile")}});
    s->addMethod(L("door.add"), L("Place a door on a wall edge."), true, schemaObject(posProps, req({"x", "y", "dir"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        Building *b = doc->building();
        Door *door = new Door(floor, intParam(p, "x"), intParam(p, "y"), dirParam(p));
        door->setTile(p.contains(L("tile")) ? entryParam(BuildingTilesMgr::instance()->catDoors()->name(), stringParam(p, "tile"))
                                            : b->doorTile());
        door->setTile(b->doorFrameTile(), 1);
        if (ctx.dryRun) { const bool v = door->isValidPos(); delete door; QJsonObject r; r.insert(L("dryRun"), true); r.insert(L("valid"), v); return r; }
        pushAdd(doc, floor, door);
        return objectInfo(floor, door);
    });
    s->addMethod(L("window.add"), L("Place a window on a wall edge."), true, schemaObject(posProps, req({"x", "y", "dir"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        Building *b = doc->building();
        Window *window = new Window(floor, intParam(p, "x"), intParam(p, "y"), dirParam(p));
        window->setTile(p.contains(L("tile")) ? entryParam(BuildingTilesMgr::instance()->catWindows()->name(), stringParam(p, "tile"))
                                              : b->windowTile());
        window->setTile(b->curtainsTile(), Window::TileCurtains);
        window->setTile(b->tile(Building::Shutters), Window::TileShutters);
        if (ctx.dryRun) { const bool v = window->isValidPos(); delete window; QJsonObject r; r.insert(L("dryRun"), true); r.insert(L("valid"), v); return r; }
        pushAdd(doc, floor, window);
        return objectInfo(floor, window);
    });
    s->addMethod(L("stairs.add"), L("Place stairs (dir W = runs west-east, N = north-south)."), true, schemaObject(posProps, req({"x", "y", "dir"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        Stairs *stairs = new Stairs(floor, intParam(p, "x"), intParam(p, "y"), dirParam(p));
        stairs->setTile(p.contains(L("tile")) ? entryParam(BuildingTilesMgr::instance()->catStairs()->name(), stringParam(p, "tile"))
                                              : doc->building()->stairsTile());
        if (ctx.dryRun) { const bool v = stairs->isValidPos(); delete stairs; QJsonObject r; r.insert(L("dryRun"), true); r.insert(L("valid"), v); return r; }
        pushAdd(doc, floor, stairs);
        return objectInfo(floor, stairs);
    });

    s->addMethod(L("wall.add"), L("Free-standing wall from x,y along dir (W = horizontal edge, N = vertical edge)."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"dir", T("string", "W or N")},
                                     {"length", T("integer")}, {"level", T("integer")},
                                     {"exterior", T("string", "Entry in exterior_walls")}, {"interior", T("string", "Entry in interior_walls")}}),
                              req({"x", "y", "dir", "length"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
        const int length = intParam(p, "length");
        if (length < 1)
            throw Error(InvalidParams, QStringLiteral("length must be >= 1"));
        WallObject *wall = new WallObject(floor, intParam(p, "x"), intParam(p, "y"), dirParam(p), length);
        wall->setTile(p.contains(L("exterior")) ? entryParam(mgr->catEWalls()->name(), stringParam(p, "exterior"))
                                                : doc->building()->exteriorWall(), WallObject::TileExterior);
        wall->setTile(p.contains(L("interior")) ? entryParam(mgr->catIWalls()->name(), stringParam(p, "interior"))
                                                : mgr->defaultInteriorWall(), WallObject::TileInterior);
        if (ctx.dryRun) { const bool v = wall->isValidPos(); delete wall; QJsonObject r; r.insert(L("dryRun"), true); r.insert(L("valid"), v); return r; }
        pushAdd(doc, floor, wall);
        return objectInfo(floor, wall);
    });

    s->addMethod(L("roof.add"), L("Roof over a rectangle. type: SlopeW, SlopeN, SlopeE, SlopeS, PeakWE, PeakNS, DormerW, DormerN, DormerE, DormerS, FlatTop."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"type", T("string")}, {"depth", T("number", "0, 0.5, 1, 1.5, 2, 2.5 or 3; default automatic")},
                                     {"level", T("integer")}}), req({"x", "y", "w", "h", "type"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        static const char *types[] = {"SlopeW", "SlopeN", "SlopeE", "SlopeS", "PeakWE", "PeakNS",
                                      "DormerW", "DormerN", "DormerE", "DormerS", "FlatTop"};
        const QString type = stringParam(p, "type");
        int t = -1;
        for (int i = 0; i < 11; ++i)
            if (type.compare(L(types[i]), Qt::CaseInsensitive) == 0)
                t = i;
        if (t < 0)
            throw Error(InvalidParams, QStringLiteral("Unknown roof type '%1'").arg(type));
        RoofObject::RoofDepth depth = RoofObject::InvalidDepth;
        if (p.contains(L("depth"))) {
            const int d2 = qRound(p.value(L("depth")).toDouble() * 2);
            if (d2 < 0 || d2 > 6)
                throw Error(InvalidParams, QStringLiteral("depth must be 0..3 in steps of 0.5"));
            depth = RoofObject::RoofDepth(d2);
        }
        RoofObject *roof = new RoofObject(floor, intParam(p, "x"), intParam(p, "y"), intParam(p, "w"), intParam(p, "h"),
                                          RoofObject::RoofType(t), depth, true, true, true, true);
        Building *b = doc->building();
        roof->setCapTiles(b->roofCapTile());
        roof->setSlopeTiles(b->roofSlopeTile());
        roof->setTopTiles(b->roofTopTile());
        roof->setDefaultCaps();
        if (ctx.dryRun) { const bool v = roof->isValidPos(); delete roof; QJsonObject r; r.insert(L("dryRun"), true); r.insert(L("valid"), v); return r; }
        pushAdd(doc, floor, roof);
        return objectInfo(floor, roof);
    });

    s->addMethod(L("furniture.list"), L("Furniture groups, or the items of one group."), false,
                 schemaObject(props({{"group", T("string", "Group label; omit to list groups")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        FurnitureGroups *groups = FurnitureGroups::instance();
        const QString label = p.value(L("group")).toString();
        QJsonArray list;
        for (FurnitureGroup *g : groups->groups()) {
            if (label.isEmpty()) {
                QJsonObject o;
                o.insert(L("group"), g->mLabel);
                o.insert(L("items"), g->mTiles.size());
                list.append(o);
                continue;
            }
            if (g->mLabel != label)
                continue;
            for (int i = 0; i < g->mTiles.size(); ++i) {
                FurnitureTiles *ft = g->mTiles.at(i);
                QJsonObject o;
                o.insert(L("index"), i);
                QJsonArray orients;
                static const char *names[] = {"W", "N", "E", "S", "SW", "NW", "NE", "SE"};
                for (int k = 0; k < FurnitureTile::OrientCount; ++k) {
                    FurnitureTile *t = ft->tile(k);
                    if (!t || t->isEmpty())
                        continue;
                    QJsonObject oo;
                    oo.insert(L("orient"), L(names[k]));
                    BuildingTile *bt = nullptr;
                    for (BuildingTile *x : t->tiles())
                        if (x) { bt = x; break; }
                    oo.insert(L("tile"), bt ? bt->name() : QString());
                    orients.append(oo);
                }
                o.insert(L("orients"), orients);
                list.append(o);
            }
        }
        QJsonObject r;
        r.insert(label.isEmpty() ? L("groups") : L("items"), list);
        return r;
    });

    s->addMethod(L("furniture.add"), L("Place furniture from furniture.list (group + index + orient)."), true,
                 schemaObject(props({{"group", T("string")}, {"index", T("integer")}, {"orient", T("string", "W, N, E, S, SW, NW, NE, SE")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"level", T("integer")}}),
                              req({"group", "index", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const QString label = stringParam(p, "group");
        FurnitureGroup *group = nullptr;
        for (FurnitureGroup *g : FurnitureGroups::instance()->groups())
            if (g->mLabel == label)
                group = g;
        if (!group)
            throw Error(NotFound, QStringLiteral("Furniture group '%1' not found").arg(label));
        const int index = intParam(p, "index");
        if (index < 0 || index >= group->mTiles.size())
            throw Error(NotFound, QStringLiteral("No item %1 in %2").arg(index).arg(label));
        static const char *names[] = {"W", "N", "E", "S", "SW", "NW", "NE", "SE"};
        const QString orient = stringParam(p, "orient", L("W")).toUpper();
        int k = -1;
        for (int i = 0; i < 8; ++i)
            if (orient == L(names[i]))
                k = i;
        if (k < 0)
            throw Error(InvalidParams, QStringLiteral("Unknown orient '%1'").arg(orient));
        FurnitureTile *ftile = group->mTiles.at(index)->tile(k);
        if (!ftile || ftile->isEmpty())
            throw Error(NotFound, QStringLiteral("That item has no %1 orientation").arg(orient));
        FurnitureObject *object = new FurnitureObject(floor, intParam(p, "x"), intParam(p, "y"));
        object->setFurnitureTile(ftile);
        if (ctx.dryRun) { const bool v = object->isValidPos(); delete object; QJsonObject r; r.insert(L("dryRun"), true); r.insert(L("valid"), v); return r; }
        pushAdd(doc, floor, object);
        return objectInfo(floor, object);
    });

    s->addMethod(L("object.list"), L("Objects on a floor."), false,
                 schemaObject(props({{"level", T("integer")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        QJsonArray list;
        for (BuildingObject *o : floor->objects())
            list.append(objectInfo(floor, o));
        QJsonObject r;
        r.insert(L("objects"), list);
        return r;
    });

    s->addMethod(L("object.delete"), L("Delete an object by index (object.list) on a floor."), true,
                 schemaObject(props({{"index", T("integer")}, {"level", T("integer")}}), req({"index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const int index = intParam(p, "index");
        if (index < 0 || index >= floor->objectCount())
            throw Error(NotFound, QStringLiteral("No object %1").arg(index));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("delete object %1").arg(index));
        doc->undoStack()->push(new RemoveObject(doc, floor, index));
        return ok();
    });

    s->addMethod(L("object.move"), L("Move an object to x,y."), true,
                 schemaObject(props({{"index", T("integer")}, {"x", T("integer")}, {"y", T("integer")}, {"level", T("integer")}}),
                              req({"index", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        const int index = intParam(p, "index");
        if (index < 0 || index >= floor->objectCount())
            throw Error(NotFound, QStringLiteral("No object %1").arg(index));
        BuildingObject *o = floor->objects().at(index);
        const QPoint pos(intParam(p, "x"), intParam(p, "y"));
        if (!o->isValidPos(pos - o->pos()))
            throw Error(OutOfBounds, QStringLiteral("Invalid position"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("move object %1").arg(index));
        doc->undoStack()->push(new MoveObject(doc, o, pos));
        return objectInfo(floor, o);
    });

    s->addMethod(L("template.list"), L("Building templates."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        for (BuildingTemplate *t : BuildingTemplates::instance()->templates())
            list.append(t->name());
        QJsonObject r;
        r.insert(L("templates"), list);
        return r;
    });

    registerBuildingEdMethods2(s);
}

} // namespace

namespace BuildingEditor {

PzBridge::Server *startBuildingEdBridge(BuildingEditorWindow *window)
{
    gWindow = window;
    Server *server = new Server(QStringLiteral("buildinged"), 47802, window);
    server->setMainWindow(window);
    server->setUndoStackProvider([]() -> QUndoStack* {
        BuildingDocument *doc = BuildingDocumentMgr::instance()->currentDocument();
        return doc ? doc->undoStack() : nullptr;
    });
    server->setCaptureProvider([window](const QJsonObject &) {
        QWidget *central = window->centralWidget();
        return (central ? central : static_cast<QWidget*>(window))->grab().toImage();
    });
    server->setInfoProvider([]() {
        QJsonObject o;
        BuildingDocument *doc = BuildingDocumentMgr::instance()->currentDocument();
        o.insert(QStringLiteral("activeDoc"), doc ? QDir::toNativeSeparators(doc->fileName()) : QString());
        o.insert(QStringLiteral("docCount"), BuildingDocumentMgr::instance()->documentCount());
        return o;
    });
    registerMethods(server);
    PzBridge::registerPathMethods(server);
    PzBridge::registerTilesReloadMethods(server);
    PzBridge::addTilesReloadAction(window);
    registerBuildingMoreMethods(server);
    // Names from the API plan for methods that were implemented under another name.
    server->addAlias(QStringLiteral("export.tmx"), QStringLiteral("building.exportTmx"));
    server->addAlias(QStringLiteral("export.binary"), QStringLiteral("building.exportBinary"));
    server->addAlias(QStringLiteral("roofCorner.add"), QStringLiteral("roof.add"));
    server->addAlias(QStringLiteral("tiles.paint"), QStringLiteral("btile.paint"));
    if (!server->start())
        return server;
    window->addDockWidget(Qt::RightDockWidgetArea, new Dock(server, window));
    return server;
}

} // namespace BuildingEditor
