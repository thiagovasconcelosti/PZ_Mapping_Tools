#include "buildingedbridge_more.h"

#include "pzbridgeserver.h"

#include "BuildingEditor/building.h"
#include "BuildingEditor/buildingdocument.h"
#include "BuildingEditor/buildingdocumentmgr.h"
#include "BuildingEditor/buildingfloor.h"
#include "BuildingEditor/buildingmap.h"
#include "BuildingEditor/buildingobjects.h"
#include "BuildingEditor/buildingreader.h"
#include "BuildingEditor/buildingtemplates.h"
#include "BuildingEditor/buildingtiles.h"
#include "BuildingEditor/buildingtmx.h"
#include "BuildingEditor/buildingundoredo.h"
#include "BuildingEditor/furnituregroups.h"
#include "buildingtilesfile.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QTcpSocket>
#include <QScopedPointer>
#include <QUndoStack>

using namespace BuildingEditor;
using namespace PzBridge;

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

BuildingDocumentMgr *docs() { return BuildingDocumentMgr::instance(); }

BuildingDocument *requireDoc()
{
    BuildingDocument *doc = docs()->currentDocument();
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

QJsonObject docInfo(BuildingDocument *doc)
{
    QJsonObject o;
    o.insert(L("path"), QDir::toNativeSeparators(doc->fileName()));
    o.insert(L("modified"), doc->isModified());
    o.insert(L("active"), doc == docs()->currentDocument());
    return o;
}

QJsonValue dryRunResult(const QString &what)
{
    QJsonObject r;
    r.insert(L("dryRun"), true);
    r.insert(L("would"), what);
    return r;
}

BuildingFloor *floorAt(Building *b, int level)
{
    if (level < 0 || level >= b->floorCount())
        throw Error(OutOfBounds, QStringLiteral("Level %1 does not exist (floors: %2)").arg(level).arg(b->floorCount()));
    return b->floor(level);
}

BuildingFloor *floorParam(BuildingDocument *doc, const QJsonObject &p, const char *key = "level")
{
    if (!p.contains(L(key)))
        return doc->currentFloor();
    return floorAt(doc->building(), intParam(p, key));
}

Room *findRoom(Building *b, const QJsonValue &v)
{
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

QJsonObject roofInfo(BuildingFloor *floor, RoofObject *roof)
{
    QJsonObject j;
    j.insert(L("index"), floor->indexOf(roof));
    j.insert(L("level"), floor->level());
    j.insert(L("x"), roof->x());
    j.insert(L("y"), roof->y());
    j.insert(L("w"), roof->width());
    j.insert(L("h"), roof->height());
    j.insert(L("type"), roof->typeToString());
    j.insert(L("depth"), roof->depthToString());
    QJsonArray capped;
    if (roof->isCappedW()) capped.append(L("W"));
    if (roof->isCappedN()) capped.append(L("N"));
    if (roof->isCappedE()) capped.append(L("E"));
    if (roof->isCappedS()) capped.append(L("S"));
    j.insert(L("capped"), capped);
    j.insert(L("capTiles"), entryName(roof->capTiles()));
    j.insert(L("slopeTiles"), entryName(roof->slopeTiles()));
    j.insert(L("topTiles"), entryName(roof->topTiles()));
    return j;
}

QJsonObject readJsonFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QJsonObject();
    return QJsonDocument::fromJson(file.readAll()).object();
}

class TileZedClient
{
public:
    explicit TileZedClient(int timeoutMs) : mTimeout(timeoutMs) {}

    QJsonValue call(const QString &method, const QJsonObject &params)
    {
        connectAndAuth();
        const QJsonObject response = request(method, params);
        if (response.contains(L("error"))) {
            const QJsonObject err = response.value(L("error")).toObject();
            throw Error(err.value(L("code")).toInt(InternalError),
                        QStringLiteral("TileZed: %1").arg(err.value(L("message")).toString()),
                        err.value(L("data")));
        }
        return response.value(L("result"));
    }

private:
    void connectAndAuth()
    {
        const QDir dir(Server::configDirectory());
        const QJsonObject discovery = readJsonFile(dir.absoluteFilePath(QStringLiteral("tilezed.json")));
        const int port = discovery.value(L("port")).toInt();
        if (port <= 0)
            throw Error(NotFound, QStringLiteral("TileZed is not running with its bridge (no tilezed.json in %1)")
                        .arg(QDir::toNativeSeparators(dir.absolutePath())));
        QString token = qEnvironmentVariable("PZBRIDGE_TOKEN");
        if (token.isEmpty()) {
            QFile file(dir.absoluteFilePath(QStringLiteral("token")));
            if (file.open(QIODevice::ReadOnly))
                token = QString::fromUtf8(file.readAll()).trimmed();
        }
        mSocket.connectToHost(QHostAddress::LocalHost, quint16(port));
        if (!mSocket.waitForConnected(3000))
            throw Error(NotFound, QStringLiteral("Could not reach TileZed on 127.0.0.1:%1: %2").arg(port).arg(mSocket.errorString()));
        QJsonObject auth;
        auth.insert(L("token"), token);
        const QJsonObject response = request(L("auth"), auth);
        if (response.contains(L("error")))
            throw Error(Unauthorized, QStringLiteral("TileZed refused the token: %1")
                        .arg(response.value(L("error")).toObject().value(L("message")).toString()));
    }

    QJsonObject request(const QString &method, const QJsonObject &params)
    {
        const int id = mNextId++;
        QJsonObject message;
        message.insert(L("jsonrpc"), L("2.0"));
        message.insert(L("id"), id);
        message.insert(L("method"), method);
        message.insert(L("params"), params);
        mSocket.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
        mSocket.flush();
        QElapsedTimer timer;
        timer.start();
        for (;;) {
            int newline;
            while ((newline = mBuffer.indexOf('\n')) >= 0) {
                const QByteArray line = mBuffer.left(newline).trimmed();
                mBuffer.remove(0, newline + 1);
                if (line.isEmpty())
                    continue;
                const QJsonObject o = QJsonDocument::fromJson(line).object();
                if (o.value(L("id")).toInt(-1) == id)
                    return o;
            }
            const qint64 left = mTimeout - timer.elapsed();
            if (left <= 0)
                throw Error(Busy, QStringLiteral("TileZed did not answer %1 within %2 ms").arg(method).arg(mTimeout));
            if (!mSocket.waitForReadyRead(int(left)) && mSocket.state() != QAbstractSocket::ConnectedState)
                throw Error(InternalError, QStringLiteral("Connection to TileZed closed: %1").arg(mSocket.errorString()));
            mBuffer += mSocket.readAll();
        }
    }

    int mTimeout;
    int mNextId = 1;
    QTcpSocket mSocket;
    QByteArray mBuffer;
};

Building *readBuilding(const QString &path)
{
    BuildingReader reader;
    Building *building = reader.read(path);
    if (!building)
        throw Error(InternalError, QStringLiteral("Could not read %1: %2").arg(QDir::toNativeSeparators(path), reader.errorString()));
    reader.fix(building);
    BuildingMap::loadNeededTilesets(building);
    return building;
}

void exportTmx(Building *building, const QString &path)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!BuildingTMX::instance()->exportTMX(building, path))
        throw Error(InternalError, QStringLiteral("TMX export failed: %1").arg(BuildingTMX::instance()->errorString()));
}

QVector<QVector<Room*> > filledGrid(Building *b, Room *room)
{
    QVector<QVector<Room*> > grid(b->width());
    for (int x = 0; x < b->width(); ++x)
        grid[x] = QVector<Room*>(b->height(), room);
    return grid;
}

} // namespace

namespace BuildingEditor {

void registerBuildingMoreMethods(Server *s)
{
    s->addMethod(L("building.toMap"), L("Export a building to .tmx (no dialog) and place it in the map open in TileZed at x,y "
                                        "through TileZed's lot.add. mode lot (default): lot object in <level>_Lots; "
                                        "mode merge: copy its tiles into the map. TileZed must be running."), false,
                 schemaObject(props({{"tbx", T("string", "Building file; default the active building")},
                                     {"tmx", T("string", "Where to write the .tmx; default next to the .tbx")},
                                     {"x", T("integer")}, {"y", T("integer")},
                                     {"level", T("integer", "Map level, default 0")},
                                     {"mode", T("string", "lot or merge")},
                                     {"timeout", T("integer", "Milliseconds to wait for TileZed, default 60000")}}),
                              req({"x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const QString mode = stringParam(p, "mode", L("lot"));
        if (mode != QLatin1String("lot") && mode != QLatin1String("merge"))
            throw Error(InvalidParams, QStringLiteral("mode must be lot or merge"));
        const int x = intParam(p, "x"), y = intParam(p, "y");
        const int level = intParam(p, "level", 0);
        const int timeout = intParam(p, "timeout", 60000);

        QString tbx = p.value(L("tbx")).toString();
        BuildingDocument *doc = nullptr;
        if (tbx.isEmpty()) {
            doc = requireDoc();
            tbx = doc->fileName();
        } else {
            tbx = QFileInfo(tbx).absoluteFilePath();
            if (!QFileInfo::exists(tbx))
                throw Error(NotFound, QStringLiteral("File not found: %1").arg(QDir::toNativeSeparators(tbx)));
        }
        QString tmx = p.value(L("tmx")).toString();
        if (tmx.isEmpty()) {
            if (tbx.isEmpty())
                throw Error(InvalidParams, QStringLiteral("This building has no file yet; pass tmx (where to export)"));
            const QFileInfo info(tbx);
            tmx = info.absoluteDir().filePath(info.completeBaseName() + QStringLiteral(".tmx"));
        }
        tmx = QFileInfo(tmx).absoluteFilePath();

        QJsonObject r;
        r.insert(L("tmx"), QDir::toNativeSeparators(tmx));
        r.insert(L("mode"), mode);
        r.insert(L("x"), x);
        r.insert(L("y"), y);
        r.insert(L("level"), level);
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }

        if (doc) {
            exportTmx(doc->building(), tmx);
        } else {
            Building *building = readBuilding(tbx);
            try {
                exportTmx(building, tmx);
            } catch (...) {
                delete building;
                throw;
            }
            delete building;
        }

        QJsonObject lot;
        lot.insert(L("path"), tmx);
        lot.insert(L("x"), x);
        lot.insert(L("y"), y);
        lot.insert(L("level"), level);
        lot.insert(L("mode"), mode);
        lot.insert(L("label"), QStringLiteral("API: building.toMap %1").arg(QFileInfo(tmx).fileName()));
        TileZedClient client(timeout);
        r.insert(L("tilezed"), client.call(L("lot.add"), lot));
        return r;
    });

    s->addMethod(L("roof.list"), L("Roof objects (all floors, or one level)."), false,
                 schemaObject(props({{"level", T("integer")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        QJsonArray list;
        for (BuildingFloor *floor : b->floors()) {
            if (p.contains(L("level")) && floor->level() != intParam(p, "level"))
                continue;
            for (BuildingObject *o : floor->objects())
                if (RoofObject *roof = o->asRoof())
                    list.append(roofInfo(floor, roof));
        }
        QJsonObject r;
        r.insert(L("roofs"), list);
        return r;
    });

    s->addMethod(L("roof.delete"), L("Delete a roof by index (from roof.list) on a level, or all roofs of the level with all=true."), true,
                 schemaObject(props({{"index", T("integer")}, {"level", T("integer")},
                                     {"all", T("boolean", "Every roof on the level")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        BuildingFloor *floor = floorParam(doc, p);
        QList<int> indexes;
        if (boolParam(p, "all", false)) {
            for (int i = 0; i < floor->objectCount(); ++i)
                if (floor->object(i)->asRoof())
                    indexes.prepend(i);
        } else {
            const int index = intParam(p, "index");
            if (index < 0 || index >= floor->objectCount() || !floor->object(index)->asRoof())
                throw Error(NotFound, QStringLiteral("No roof with index %1 on level %2 (see roof.list)").arg(index).arg(floor->level()));
            indexes << index;
        }
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("delete %1 roof(s)").arg(indexes.size()));
        for (int index : indexes)
            doc->undoStack()->push(new RemoveObject(doc, floor, index));
        QJsonObject r;
        r.insert(L("deleted"), indexes.size());
        return r;
    });

    s->addMethod(L("room.fill"), L("Flood fill from x,y: the connected cells holding the same room as x,y (or empty) get the room. "
                                   "Free-standing walls stop the fill unless walls=false. room \"\" erases."), true,
                 schemaObject(props({{"room", T("string", "Index, name or internalName; empty string erases")},
                                     {"x", T("integer")}, {"y", T("integer")}, {"level", T("integer")},
                                     {"walls", T("boolean", "Walls block the fill (default true)")}}),
                              req({"room", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        BuildingFloor *floor = floorParam(doc, p);
        const QJsonValue roomValue = p.value(L("room"));
        const bool erase = roomValue.isString() && roomValue.toString().isEmpty();
        Room *room = erase ? nullptr : findRoom(b, roomValue);
        const int x0 = intParam(p, "x"), y0 = intParam(p, "y");
        const int w = b->width(), h = b->height();
        if (x0 < 0 || y0 < 0 || x0 >= w || y0 >= h)
            throw Error(OutOfBounds, QStringLiteral("%1,%2 is outside the building (%3x%4)").arg(x0).arg(y0).arg(w).arg(h));

        QSet<QPair<int, int> > northWalls, westWalls;
        if (boolParam(p, "walls", true)) {
            for (BuildingObject *o : floor->objects()) {
                WallObject *wall = o->asWall();
                if (!wall)
                    continue;
                const QRect r = wall->bounds();
                for (int x = r.left(); x <= r.right(); ++x)
                    for (int y = r.top(); y <= r.bottom(); ++y)
                        (wall->isW() ? northWalls : westWalls).insert(qMakePair(x, y));
            }
        }

        QVector<QVector<Room*> > grid = floor->grid();
        Room *seed = grid[x0][y0];
        QVector<QVector<bool> > seen(w, QVector<bool>(h, false));
        QList<QPoint> stack;
        stack << QPoint(x0, y0);
        seen[x0][y0] = true;
        QRect bounds;
        int count = 0;
        while (!stack.isEmpty()) {
            const QPoint c = stack.takeLast();
            grid[c.x()][c.y()] = room;
            bounds |= QRect(c, QSize(1, 1));
            ++count;
            const struct { int dx, dy; bool blocked; } steps[] = {
                {0, -1, northWalls.contains(qMakePair(c.x(), c.y()))},
                {0, 1, northWalls.contains(qMakePair(c.x(), c.y() + 1))},
                {-1, 0, westWalls.contains(qMakePair(c.x(), c.y()))},
                {1, 0, westWalls.contains(qMakePair(c.x() + 1, c.y()))},
            };
            for (const auto &st : steps) {
                const int nx = c.x() + st.dx, ny = c.y() + st.dy;
                if (st.blocked || nx < 0 || ny < 0 || nx >= w || ny >= h || seen[nx][ny] || floor->grid()[nx][ny] != seed)
                    continue;
                seen[nx][ny] = true;
                stack << QPoint(nx, ny);
            }
        }

        QJsonObject r;
        r.insert(L("filled"), seed == room ? 0 : count);
        QJsonObject jb;
        jb.insert(L("x"), bounds.x()); jb.insert(L("y"), bounds.y());
        jb.insert(L("w"), bounds.width()); jb.insert(L("h"), bounds.height());
        r.insert(L("bounds"), jb);
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }
        if (seed != room)
            doc->undoStack()->push(new SwapFloorGrid(doc, floor, grid, erase ? "Erase Rooms" : "Fill Room"));
        return r;
    });

    s->addMethod(L("building.fromTemplate"), L("New building w x h from a template (template.list), with the template's first room "
                                               "(or room) painted over the whole footprint on every floor."), false,
                 schemaObject(props({{"template", T("string")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"floors", T("integer", "Default 1")},
                                     {"room", T("string", "Template room name or internalName; default the first; empty string = no room")},
                                     {"path", T("string", "Save here right away")}}),
                              req({"template", "w", "h"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const int w = intParam(p, "w"), h = intParam(p, "h");
        if (w < 1 || h < 1 || w > MAX_BUILDING_DIMENSION || h > MAX_BUILDING_DIMENSION)
            throw Error(InvalidParams, QStringLiteral("Size must be 1..%1").arg(MAX_BUILDING_DIMENSION));
        const int floors = intParam(p, "floors", 1);
        if (floors < 1 || floors > MAX_BUILDING_FLOORS)
            throw Error(InvalidParams, QStringLiteral("floors must be 1..%1").arg(MAX_BUILDING_FLOORS));
        const QString tname = stringParam(p, "template");
        BuildingTemplate *tmpl = nullptr;
        for (BuildingTemplate *t : BuildingTemplates::instance()->templates())
            if (t->name() == tname)
                tmpl = t;
        if (!tmpl)
            throw Error(NotFound, QStringLiteral("Template '%1' not found (see template.list)").arg(tname));

        Building *building = new Building(w, h, tmpl);
        Room *room = nullptr;
        try {
            if (p.contains(L("room"))) {
                const QString rname = stringParam(p, "room");
                if (!rname.isEmpty())
                    room = findRoom(building, rname);
            } else if (building->roomCount() > 0) {
                room = building->room(0);
            }
        } catch (...) {
            delete building;
            throw;
        }
        for (int i = 0; i < floors; ++i) {
            BuildingFloor *floor = new BuildingFloor(building, i);
            building->insertFloor(i, floor);
            if (room)
                floor->setGrid(filledGrid(building, room));
        }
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
        r.insert(L("template"), tname);
        r.insert(L("room"), room ? room->internalName : QString());
        r.insert(L("floors"), floors);
        if (!missing.isEmpty())
            r.insert(L("missingTilesets"), QJsonArray::fromStringList(missing));
        return r;
    });

    s->addMethod(L("floor.copy"), L("Insert a copy of floor from (rooms and objects) at index to (default: on top)."), true,
                 schemaObject(props({{"from", T("integer")}, {"to", T("integer", "Default: above the top floor")},
                                     {"rooms", T("boolean", "Copy the room grid (default true)")},
                                     {"objects", T("boolean", "Copy doors, windows, walls, furniture, roofs... (default true)")}}),
                              req({"from"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingDocument *doc = requireDoc();
        Building *b = doc->building();
        BuildingFloor *source = floorAt(b, intParam(p, "from"));
        const int to = intParam(p, "to", b->floorCount());
        if (to < 0 || to > b->floorCount() || b->floorCount() >= MAX_BUILDING_FLOORS)
            throw Error(OutOfBounds, QStringLiteral("Invalid floor index %1").arg(to));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("copy floor %1 to %2").arg(source->level()).arg(to));
        BuildingFloor *floor = source->clone();
        if (!boolParam(p, "rooms", true))
            floor->setGrid(filledGrid(b, nullptr));
        if (!boolParam(p, "objects", true))
            while (floor->objectCount() > 0)
                delete floor->removeObject(0);
        floor->setLevel(to);
        doc->undoStack()->push(new InsertFloor(doc, to, floor));
        doc->setCurrentFloor(b->floor(to));
        QJsonObject r;
        r.insert(L("level"), to);
        r.insert(L("floors"), b->floorCount());
        r.insert(L("objects"), floor->objectCount());
        return r;
    });

    // ---- catalogues: add your own tiles and furniture (writes BuildingTiles.txt / BuildingFurniture.txt)
    s->addMethod(L("tiles.addEntry"), L("Add a tile (e.g. my_sheet_0) to a BuildingTiles category (exterior_walls, floors, doors...). "
                                        "Writes BuildingTiles.txt; not undoable. Returns the entry index."), false,
                 schemaObject(props({{"category", T("string", "Category name from tiles.categories")},
                                     {"tile", T("string", "First tile of the entry, sheet_N")}}), req({"category", "tile"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        BuildingTilesMgr *mgr = BuildingTilesMgr::instance();
        BuildingTileCategory *cat = mgr->category(stringParam(p, "category"));
        if (!cat)
            throw Error(NotFound, QStringLiteral("Unknown category (see tiles.categories)"));
        const QString tile = stringParam(p, "tile").trimmed();
        QString sheet;
        int index = -1;
        if (!BuildingTilesMgr::parseTileName(tile, sheet, index))
            throw Error(InvalidParams, QStringLiteral("tile must look like sheet_N"));
        BuildingTileEntry *entry = cat->createEntryFromSingleTile(tile);
        if (!entry)
            throw Error(InvalidParams, QStringLiteral("Could not make an entry from %1").arg(tile));
        if (BuildingTileEntry *same = cat->findMatch(entry)) {
            delete entry;
            QJsonObject r;
            r.insert(L("index"), cat->indexOf(same));
            r.insert(L("existed"), true);
            return r;
        }
        if (ctx.dryRun) {
            delete entry;
            return dryRunResult(QStringLiteral("Add %1 to %2").arg(tile, cat->name()));
        }
        cat->insertEntry(cat->entryCount(), entry);
        BuildingTilesFile file;
        if (!file.write(mgr->txtPath(), mgr->revision() + 1, mgr->sourceRevision(), mgr->categories().toVector()))
            throw Error(InternalError, QStringLiteral("Could not write BuildingTiles.txt: %1").arg(file.errorString()));
        mgr->setRevision(mgr->revision() + 1);
        QJsonObject r;
        r.insert(L("index"), cat->indexOf(entry));
        r.insert(L("file"), QDir::toNativeSeparators(mgr->txtPath()));
        return r;
    });

    s->addMethod(L("furniture.create"), L("Add a furniture item to a group (created if missing). tiles: {W,N,E,S,...: \"sheet_N\" "
                                          "or rows [[\"a_0\",\"a_1\"],[...]]}. Writes BuildingFurniture.txt; not undoable."), false,
                 schemaObject(props({{"group", T("string")}, {"tiles", T("object", "Orientation -> tile name or rows of tile names")},
                                     {"layer", T("string", "Furniture (default), Walls, WallOverlay, WallFurniture, Frames, Doors, Roof, FloorFurniture")},
                                     {"corners", T("boolean", "Item has SW/NW/NE/SE corner pieces")}}),
                              req({"group", "tiles"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        FurnitureGroups *groups = FurnitureGroups::instance();
        const QString label = stringParam(p, "group").trimmed();
        if (label.isEmpty())
            throw Error(InvalidParams, QStringLiteral("group must not be empty"));
        const QJsonObject tiles = p.value(L("tiles")).toObject();
        if (tiles.isEmpty())
            throw Error(InvalidParams, QStringLiteral("tiles is empty"));
        static const char *names[] = {"W", "N", "E", "S", "SW", "NW", "NE", "SE"};
        QScopedPointer<FurnitureTiles> ft(new FurnitureTiles(boolParam(p, "corners", false)));
        const QString layer = stringParam(p, "layer", QStringLiteral("Furniture"));
        const FurnitureTiles::FurnitureLayer fl = FurnitureTiles::layerFromString(layer);
        if (fl == FurnitureTiles::InvalidLayer)
            throw Error(InvalidParams, QStringLiteral("Unknown layer %1").arg(layer));
        ft->setLayer(fl);
        for (auto it = tiles.begin(); it != tiles.end(); ++it) {
            int orient = -1;
            for (int k = 0; k < FurnitureTile::OrientCount; ++k)
                if (it.key().compare(L(names[k]), Qt::CaseInsensitive) == 0)
                    orient = k;
            if (orient < 0)
                throw Error(InvalidParams, QStringLiteral("Unknown orientation %1 (W, N, E, S, SW, NW, NE, SE)").arg(it.key()));
            QJsonArray rows;
            if (it.value().isString())
                rows.append(QJsonArray{it.value()});
            else
                rows = it.value().toArray();
            FurnitureTile *t = ft->tile(orient);
            for (int y = 0; y < rows.size(); ++y) {
                const QJsonArray row = rows.at(y).toArray();
                for (int x = 0; x < row.size(); ++x) {
                    const QString name = row.at(x).toString().trimmed();
                    if (name.isEmpty())
                        continue;
                    QString sheet;
                    int idx;
                    if (!BuildingTilesMgr::parseTileName(name, sheet, idx))
                        throw Error(InvalidParams, QStringLiteral("Bad tile name %1").arg(name));
                    t->setTile(x, y, BuildingTilesMgr::instance()->get(name));
                }
            }
        }
        if (ft->isEmpty())
            throw Error(InvalidParams, QStringLiteral("No tile given"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Add furniture to %1").arg(label));
        FurnitureGroup *group = nullptr;
        for (FurnitureGroup *g : groups->groups())
            if (g->mLabel == label)
                group = g;
        if (!group) {
            group = new FurnitureGroup;
            group->mLabel = label;
            groups->addGroup(group);
        }
        FurnitureTiles *item = ft.take();
        item->setGroup(group);
        group->mTiles.append(item);
        if (!groups->writeTxt())
            throw Error(InternalError, QStringLiteral("Could not write BuildingFurniture.txt: %1").arg(groups->errorString()));
        QJsonObject r;
        r.insert(L("group"), label);
        r.insert(L("index"), group->mTiles.size() - 1);
        r.insert(L("file"), QDir::toNativeSeparators(groups->txtPath()));
        return r;
    });
}

} // namespace BuildingEditor
