#include "worldedbridge.h"

#include "pzbridgedock.h"
#include "pzbridgeserver.h"

#include "celldocument.h"
#include "documentmanager.h"
#include "lotfilesmanager256.h"
#include "mainwindow.h"
#include "world.h"
#include "worldcell.h"
#include "worlddocument.h"
#include "worldreader.h"
#include "worldscene.h"
#include "worldview.h"

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QSet>
#include <QTimer>

using namespace PzBridge;

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

MainWindow *gWindow = nullptr;

DocumentManager *docs() { return DocumentManager::instance(); }

template <typename F>
void runWithoutDialogs(F f, QString *closedTitle)
{
    QTimer guard;
    guard.setInterval(50);
    QObject::connect(&guard, &QTimer::timeout, [closedTitle]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (modal && modal->objectName() != QLatin1String("PZToolsLoadingDialog")) {
            if (closedTitle)
                *closedTitle = modal->windowTitle();
            modal->close();
        }
    });
    guard.start();
    f();
    guard.stop();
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

QJsonObject T(const char *type, const char *description = nullptr)
{
    return schemaType(type, description ? L(description) : QString());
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

QString cleanPath(const QString &path)
{
    return QDir::cleanPath(QFileInfo(QDir::fromNativeSeparators(path)).absoluteFilePath());
}

bool samePath(const QString &a, const QString &b)
{
    return cleanPath(a).compare(cleanPath(b), Qt::CaseInsensitive) == 0;
}

QString native(const QString &path)
{
    return QDir::toNativeSeparators(path);
}

WorldDocument *worldOf(Document *doc)
{
    if (!doc)
        return nullptr;
    if (CellDocument *cellDoc = doc->asCellDocument())
        return cellDoc->worldDocument();
    return doc->asWorldDocument();
}

WorldDocument *requireWorld(const QJsonObject &p)
{
    const QString path = p.value(L("doc")).toString();
    if (!path.isEmpty()) {
        for (Document *doc : docs()->documents()) {
            WorldDocument *worldDoc = doc->asWorldDocument();
            if (worldDoc && samePath(worldDoc->fileName(), path))
                return worldDoc;
        }
        throw Error(NotFound, QStringLiteral("World not open: %1").arg(path));
    }
    WorldDocument *worldDoc = worldOf(docs()->currentDocument());
    if (!worldDoc)
        throw Error(NoDocument, QStringLiteral("No world is open in WorldEd"));
    return worldDoc;
}

WorldCell *requireCell(WorldDocument *worldDoc, int x, int y)
{
    World *world = worldDoc->world();
    WorldCell *cell = world->cellAt(x, y);
    if (!cell)
        throw Error(OutOfBounds, QStringLiteral("Cell %1,%2 is outside the world (%3x%4)")
                    .arg(x).arg(y).arg(world->width()).arg(world->height()));
    return cell;
}

QRect rectParam(const QJsonObject &p, World *world)
{
    const QJsonValue v = p.value(L("rect"));
    if (v.isUndefined() || v.isNull())
        return world->bounds();
    const QJsonArray a = v.toArray();
    if (a.size() != 4)
        throw Error(InvalidParams, QStringLiteral("rect must be [x, y, w, h] in cells"));
    for (const QJsonValue &n : a) {
        if (!n.isDouble())
            throw Error(InvalidParams, QStringLiteral("rect must be [x, y, w, h] in cells"));
    }
    const QRect r(a.at(0).toInt(), a.at(1).toInt(), a.at(2).toInt(), a.at(3).toInt());
    if (r.width() <= 0 || r.height() <= 0)
        throw Error(InvalidParams, QStringLiteral("rect w and h must be positive"));
    return r.intersected(world->bounds());
}

QJsonArray point(int x, int y)
{
    QJsonArray a;
    a.append(x);
    a.append(y);
    return a;
}

QJsonObject cellJson(WorldCell *cell)
{
    QJsonObject o;
    o.insert(L("x"), cell->x());
    o.insert(L("y"), cell->y());
    const QPoint display = cell->displayPos();
    o.insert(L("display"), point(display.x(), display.y()));
    const QString map = cell->mapFilePath();
    o.insert(L("map"), native(map));
    if (!map.isEmpty())
        o.insert(L("mapExists"), QFileInfo(map).isFile());
    o.insert(L("lots"), cell->lots().size());
    o.insert(L("objects"), cell->objects().size());
    if (!cell->chunkDataOverrideFilePath().isEmpty())
        o.insert(L("chunkDataOverride"), native(cell->chunkDataOverrideFilePath()));
    return o;
}

QJsonObject lotJson(WorldCellLot *lot, int index)
{
    QJsonObject o;
    o.insert(L("index"), index);
    o.insert(L("map"), native(lot->mapName()));
    o.insert(L("x"), lot->x());
    o.insert(L("y"), lot->y());
    o.insert(L("level"), lot->level());
    o.insert(L("width"), lot->width());
    o.insert(L("height"), lot->height());
    return o;
}

QJsonObject holderJson(const PropertyHolder *holder)
{
    QJsonObject o;
    QJsonArray properties;
    for (Property *p : holder->properties()) {
        QJsonObject j;
        j.insert(L("name"), p->mDefinition ? p->mDefinition->mName : QString());
        j.insert(L("value"), p->mValue);
        properties.append(j);
    }
    QJsonArray templates;
    for (PropertyTemplate *pt : holder->templates())
        templates.append(pt->mName);
    o.insert(L("properties"), properties);
    o.insert(L("templates"), templates);
    return o;
}

QJsonObject lotSettingsJson(const GenerateLotsSettings &s)
{
    QJsonObject o;
    o.insert(L("exportDir"), native(s.exportDir));
    o.insert(L("zombieSpawnMap"), native(s.zombieSpawnMap));
    o.insert(L("biomeMap"), native(s.biomeMap));
    o.insert(L("tileDefFolder"), native(s.tileDefFolder));
    o.insert(L("worldOrigin"), point(s.worldOrigin.x(), s.worldOrigin.y()));
    o.insert(L("numberOfThreads"), s.numberOfThreads);
    o.insert(L("preservePlacedTrees"), s.preservePlacedTrees);
    o.insert(L("exportTextSources"), s.exportTextSources);
    return o;
}

QJsonObject worldInfo(WorldDocument *worldDoc)
{
    World *world = worldDoc->world();
    QJsonObject o;
    o.insert(L("path"), native(worldDoc->fileName()));
    o.insert(L("modified"), worldDoc->isModified());
    o.insert(L("active"), worldOf(docs()->currentDocument()) == worldDoc);
    o.insert(L("width"), world->width());
    o.insert(L("height"), world->height());
    o.insert(L("gridFormat"), worldGridFormatName(world->gridFormat()));
    o.insert(L("cellSize"), world->cellSize());
    int withMap = 0, lots = 0, objects = 0;
    for (WorldCell *cell : world->cells()) {
        if (!cell->mapFilePath().isEmpty())
            ++withMap;
        lots += cell->lots().size();
        objects += cell->objects().size();
    }
    o.insert(L("cellsWithMap"), withMap);
    o.insert(L("lots"), lots);
    o.insert(L("objects"), objects);
    o.insert(L("roads"), world->roads().size());
    QJsonArray selected;
    for (WorldCell *cell : worldDoc->selectedCells())
        selected.append(point(cell->x(), cell->y()));
    o.insert(L("selectedCells"), selected);
    o.insert(L("generateLots"), lotSettingsJson(world->getGenerateLotsSettings()));
    const LuaSettings &lua = world->getLuaSettings();
    QJsonObject luaJson;
    luaJson.insert(L("spawnPointsFile"), native(lua.spawnPointsFile));
    luaJson.insert(L("worldObjectsFile"), native(lua.worldObjectsFile));
    luaJson.insert(L("roomTonesFile"), native(lua.roomTonesFile));
    o.insert(L("lua"), luaJson);
    return o;
}

QHash<QString, QDateTime> snapshotFiles(const QString &dir)
{
    QHash<QString, QDateTime> files;
    QDirIterator it(dir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        files.insert(path, it.fileInfo().lastModified());
    }
    return files;
}

QImage captureView(const QJsonObject &p)
{
    Document *doc = docs()->currentDocument();
    BaseGraphicsView *view = doc ? doc->view() : nullptr;
    if (!view)
        return gWindow ? gWindow->grab().toImage() : QImage();
    if (WorldView *worldView = dynamic_cast<WorldView*>(view)) {
        if (p.contains(L("x")) && p.contains(L("y")) && worldView->scene()) {
            const qreal w = p.value(L("w")).toInt(1), h = p.value(L("h")).toInt(1);
            worldView->centerOn(worldView->scene()->cellToPixelCoords(
                                    p.value(L("x")).toInt() + w / 2, p.value(L("y")).toInt() + h / 2));
        }
    }
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    return view->viewport()->grab().toImage();
}

QJsonObject cellParams()
{
    return props({{"x", T("integer", "Cell column in project coordinates")},
                  {"y", T("integer", "Cell row in project coordinates")}});
}

void registerMethods(Server *s)
{
    QJsonObject rectSchema = T("array", "[x, y, w, h] in cells, project coordinates");
    rectSchema.insert(L("items"), T("integer"));

    s->addMethod(L("world.open"), L("Open a .pzw world (or switch to it if already open)."), false,
                 schemaObject(props({{"path", T("string")}}), req({"path"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const QString path = cleanPath(stringParam(p, "path"));
        if (!QFileInfo(path).isFile())
            throw Error(NotFound, QStringLiteral("File not found: %1").arg(native(path)));
        for (Document *doc : docs()->documents()) {
            WorldDocument *worldDoc = doc->asWorldDocument();
            if (worldDoc && samePath(worldDoc->fileName(), path)) {
                docs()->setCurrentDocument(worldDoc);
                QJsonObject r = worldInfo(worldDoc);
                r.insert(L("doc"), native(worldDoc->fileName()));
                r.insert(L("alreadyOpen"), true);
                return r;
            }
        }
        bool opened = false;
        QString closed;
        runWithoutDialogs([&]() { opened = gWindow->openFile(path); }, &closed);
        WorldDocument *worldDoc = opened ? worldOf(docs()->currentDocument()) : nullptr;
        if (!worldDoc) {
            WorldReader reader;
            World *world = reader.readWorld(path);
            const QString reason = world ? closed : reader.errorString();
            delete world;
            throw Error(InternalError, QStringLiteral("Could not open %1: %2")
                        .arg(native(path), reason.isEmpty() ? QStringLiteral("unknown error") : reason));
        }
        QJsonObject r = worldInfo(worldDoc);
        r.insert(L("doc"), native(worldDoc->fileName()));
        r.insert(L("alreadyOpen"), false);
        return r;
    });

    s->addMethod(L("world.save"), L("Save the world, optionally to a new .pzw path."), false,
                 schemaObject(props({{"path", T("string")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        QString path = stringParam(p, "path", QString());
        if (path.isEmpty())
            path = worldDoc->fileName();
        if (path.isEmpty())
            throw Error(InvalidParams, QStringLiteral("The world has no file yet; pass path"));
        path = cleanPath(path);
        if (worldOf(docs()->currentDocument()) != worldDoc)
            docs()->setCurrentDocument(worldDoc);
        bool saved = false;
        QString closed;
        runWithoutDialogs([&]() { saved = gWindow->saveFile(path); }, &closed);
        if (!saved)
            throw Error(InternalError, QStringLiteral("Could not save %1%2")
                        .arg(native(path), closed.isEmpty() ? QString() : QStringLiteral(": ") + closed));
        QJsonObject r;
        r.insert(L("path"), native(path));
        if (!closed.isEmpty())
            r.insert(L("warning"), closed);
        return r;
    });

    s->addMethod(L("world.info"), L("Size, grid format, counts and Generate Lots settings of the world."), false,
                 QJsonObject(),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        QJsonObject r = worldInfo(worldDoc);
        QJsonArray open;
        for (Document *doc : docs()->documents()) {
            if (WorldDocument *wd = doc->asWorldDocument())
                open.append(native(wd->fileName()));
        }
        r.insert(L("openWorlds"), open);
        return r;
    });

    s->addMethod(L("world.cells"), L("Cells and the .tmx assigned to each. Only cells with a map unless all is true."), false,
                 schemaObject(props({{"rect", rectSchema},
                                     {"all", T("boolean", "Include cells without a map")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        World *world = worldDoc->world();
        const QRect r = rectParam(p, world);
        const bool all = boolParam(p, "all", false);
        QJsonArray cells;
        for (int y = r.top(); y <= r.bottom(); ++y) {
            for (int x = r.left(); x <= r.right(); ++x) {
                WorldCell *cell = world->cellAt(x, y);
                if (!cell || (!all && cell->mapFilePath().isEmpty()))
                    continue;
                cells.append(cellJson(cell));
            }
        }
        QJsonObject o;
        o.insert(L("width"), world->width());
        o.insert(L("height"), world->height());
        o.insert(L("count"), cells.size());
        o.insert(L("cells"), cells);
        return o;
    });

    QJsonObject setMapProps = cellParams();
    setMapProps.insert(L("tmx"), T("string", "Path of an existing .tmx"));
    s->addMethod(L("cell.setMap"), L("Assign a .tmx to a cell (one undo step)."), true,
                 schemaObject(setMapProps, req({"x", "y", "tmx"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        WorldCell *cell = requireCell(worldDoc, intParam(p, "x"), intParam(p, "y"));
        const QFileInfo info(cleanPath(stringParam(p, "tmx")));
        if (!info.isFile())
            throw Error(NotFound, QStringLiteral("File not found: %1").arg(native(info.filePath())));
        if (info.suffix().compare(QLatin1String("tmx"), Qt::CaseInsensitive) != 0)
            throw Error(InvalidParams, QStringLiteral("Expected a .tmx file: %1").arg(native(info.filePath())));
        const QString map = info.canonicalFilePath();
        QJsonObject r;
        r.insert(L("x"), cell->x());
        r.insert(L("y"), cell->y());
        r.insert(L("previous"), native(cell->mapFilePath()));
        r.insert(L("map"), native(map));
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }
        if (cell->mapFilePath().isEmpty() || !samePath(cell->mapFilePath(), map))
            worldDoc->setCellMapName(cell, map);
        r.insert(L("ok"), true);
        return r;
    });

    s->addMethod(L("cell.clearMap"), L("Remove the .tmx from a cell, keeping its lots and objects (one undo step)."), true,
                 schemaObject(cellParams(), req({"x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        WorldCell *cell = requireCell(worldDoc, intParam(p, "x"), intParam(p, "y"));
        QJsonObject r;
        r.insert(L("x"), cell->x());
        r.insert(L("y"), cell->y());
        r.insert(L("previous"), native(cell->mapFilePath()));
        r.insert(L("cleared"), !cell->mapFilePath().isEmpty());
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }
        if (!cell->mapFilePath().isEmpty())
            worldDoc->setCellMapName(cell, QString());
        r.insert(L("ok"), true);
        return r;
    });

    s->addMethod(L("world.lots"), L("Every lot (.tbx/.tmx placed in a cell), optionally limited to a rect of cells."), false,
                 schemaObject(props({{"rect", rectSchema}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        World *world = worldDoc->world();
        const QRect r = rectParam(p, world);
        QJsonArray lots;
        for (int y = r.top(); y <= r.bottom(); ++y) {
            for (int x = r.left(); x <= r.right(); ++x) {
                WorldCell *cell = world->cellAt(x, y);
                if (!cell)
                    continue;
                for (int i = 0; i < cell->lots().size(); ++i) {
                    QJsonObject o = lotJson(cell->lots().at(i), i);
                    o.insert(L("cell"), point(x, y));
                    lots.append(o);
                }
            }
        }
        QJsonObject o;
        o.insert(L("count"), lots.size());
        o.insert(L("lots"), lots);
        return o;
    });

    s->addMethod(L("cell.lots"), L("Lots of one cell, in draw order. x, y are tiles inside the cell."), false,
                 schemaObject(cellParams(), req({"x", "y"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        WorldCell *cell = requireCell(worldDoc, intParam(p, "x"), intParam(p, "y"));
        QJsonArray lots;
        for (int i = 0; i < cell->lots().size(); ++i)
            lots.append(lotJson(cell->lots().at(i), i));
        QJsonObject o = cellJson(cell);
        o.insert(L("lots"), lots);
        return o;
    });

    s->addMethod(L("world.properties"), L("Property definitions, enums and templates of the world; with x, y also that cell's properties."), false,
                 schemaObject(cellParams()),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        World *world = worldDoc->world();
        QJsonArray definitions;
        for (PropertyDef *pd : world->propertyDefinitions()) {
            QJsonObject o;
            o.insert(L("name"), pd->mName);
            o.insert(L("default"), pd->mDefaultValue);
            o.insert(L("description"), pd->mDescription);
            if (pd->mEnum)
                o.insert(L("enum"), pd->mEnum->name());
            definitions.append(o);
        }
        QJsonArray enums;
        for (PropertyEnum *pe : world->propertyEnums()) {
            QJsonObject o;
            o.insert(L("name"), pe->name());
            o.insert(L("values"), QJsonArray::fromStringList(pe->values()));
            o.insert(L("multi"), pe->isMulti());
            enums.append(o);
        }
        QJsonArray templates;
        for (PropertyTemplate *pt : world->propertyTemplates()) {
            QJsonObject o = holderJson(pt);
            o.insert(L("name"), pt->mName);
            o.insert(L("description"), pt->mDescription);
            templates.append(o);
        }
        QJsonObject r;
        r.insert(L("definitions"), definitions);
        r.insert(L("enums"), enums);
        r.insert(L("templates"), templates);
        if (p.contains(L("x")) || p.contains(L("y"))) {
            WorldCell *cell = requireCell(worldDoc, intParam(p, "x"), intParam(p, "y"));
            QJsonObject c = holderJson(cell);
            c.insert(L("x"), cell->x());
            c.insert(L("y"), cell->y());
            r.insert(L("cell"), c);
        }
        return r;
    });

    QJsonObject settingsProps = props({
        {"exportDir", T("string")}, {"zombieSpawnMap", T("string")}, {"tileDefFolder", T("string")},
        {"numberOfThreads", T("integer")}, {"preservePlacedTrees", T("boolean")},
        {"exportTextSources", T("boolean")}});
    QJsonObject origin = T("array", "[x, y] world origin in cells");
    origin.insert(L("items"), T("integer"));
    settingsProps.insert(L("worldOrigin"), origin);
    QJsonObject cellsSchema;
    cellsSchema.insert(L("description"), L("[[x, y], ...] in project coordinates, or \"all\" for every cell with a map"));
    QJsonObject holesSchema = T("string", "report (default), nearest or tile");
    holesSchema.insert(L("enum"), QJsonArray::fromStringList(QStringList() << L("report") << L("nearest") << L("tile")));
    s->addMethod(L("world.generateLots"), L("Generate .lotheader/.lotpack/chunkdata for cells, without dialogs. "
                                            "Waits until done and returns the files written."), true,
                 schemaObject(props({{"cells", cellsSchema},
                                     {"settings", schemaObject(settingsProps)},
                                     {"fillHoles", holesSchema},
                                     {"fillTile", T("string", "Tile used when fillHoles is tile")}}),
                              req({"cells"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *worldDoc = requireWorld(p);
        World *world = worldDoc->world();
        LotFilesManager256 *manager = LotFilesManager256::instance();
        if (manager->isRunning())
            throw Error(Busy, QStringLiteral("Lot generation is already running"));

        QList<WorldCell*> cells;
        QJsonArray skipped;
        const QJsonValue cellsValue = p.value(L("cells"));
        if (cellsValue.isString()) {
            if (cellsValue.toString() != QLatin1String("all"))
                throw Error(InvalidParams, QStringLiteral("cells must be [[x, y], ...] or \"all\""));
            for (WorldCell *cell : world->cells()) {
                if (!cell->mapFilePath().isEmpty())
                    cells += cell;
            }
        } else if (cellsValue.isArray()) {
            for (const QJsonValue &v : cellsValue.toArray()) {
                const QJsonArray a = v.toArray();
                if (a.size() != 2 || !a.at(0).isDouble() || !a.at(1).isDouble())
                    throw Error(InvalidParams, QStringLiteral("cells must be [[x, y], ...] or \"all\""));
                WorldCell *cell = requireCell(worldDoc, a.at(0).toInt(), a.at(1).toInt());
                if (cell->mapFilePath().isEmpty())
                    skipped.append(point(cell->x(), cell->y()));
                else if (!cells.contains(cell))
                    cells += cell;
            }
        } else {
            throw Error(InvalidParams, QStringLiteral("cells must be [[x, y], ...] or \"all\""));
        }
        if (cells.isEmpty()) {
            QJsonObject data;
            data.insert(L("skippedNoMap"), skipped);
            throw Error(InvalidParams, QStringLiteral("None of the cells has a .tmx assigned"), data);
        }

        GenerateLotsSettings settings = world->getGenerateLotsSettings();
        const QJsonObject sp = p.value(L("settings")).toObject();
        if (sp.contains(L("exportDir")))
            settings.exportDir = cleanPath(stringParam(sp, "exportDir"));
        if (sp.contains(L("zombieSpawnMap")))
            settings.zombieSpawnMap = cleanPath(stringParam(sp, "zombieSpawnMap"));
        if (sp.contains(L("tileDefFolder")))
            settings.tileDefFolder = cleanPath(stringParam(sp, "tileDefFolder"));
        if (sp.contains(L("numberOfThreads")))
            settings.numberOfThreads = qMax(1, intParam(sp, "numberOfThreads"));
        if (sp.contains(L("preservePlacedTrees")))
            settings.preservePlacedTrees = boolParam(sp, "preservePlacedTrees", settings.preservePlacedTrees);
        if (sp.contains(L("exportTextSources")))
            settings.exportTextSources = boolParam(sp, "exportTextSources", settings.exportTextSources);
        if (sp.contains(L("worldOrigin"))) {
            const QJsonArray a = sp.value(L("worldOrigin")).toArray();
            if (a.size() != 2)
                throw Error(InvalidParams, QStringLiteral("worldOrigin must be [x, y]"));
            settings.worldOrigin = QPoint(a.at(0).toInt(), a.at(1).toInt());
        }
        if (settings.exportDir.isEmpty() || !QFileInfo(settings.exportDir).isDir())
            throw Error(InvalidParams, QStringLiteral("Export directory does not exist: '%1'. Pass settings.exportDir.")
                        .arg(native(settings.exportDir)));
        if (settings.zombieSpawnMap.isEmpty() || !QFileInfo(settings.zombieSpawnMap).isFile())
            throw Error(InvalidParams, QStringLiteral("Zombie spawn map not found: '%1'. Pass settings.zombieSpawnMap.")
                        .arg(native(settings.zombieSpawnMap)));

        const QString holes = stringParam(p, "fillHoles", QStringLiteral("report"));
        const QString fillTile = stringParam(p, "fillTile", QString());
        if (holes == QLatin1String("tile") && fillTile.isEmpty())
            throw Error(InvalidParams, QStringLiteral("fillHoles tile needs fillTile"));
        if (holes != QLatin1String("report") && holes != QLatin1String("nearest") && holes != QLatin1String("tile"))
            throw Error(InvalidParams, QStringLiteral("fillHoles must be report, nearest or tile"));

        QJsonArray sourceCells;
        QJsonArray expected;
        QSet<QPair<int, int>> seen;
        for (WorldCell *cell : cells) {
            sourceCells.append(point(cell->x(), cell->y()));
            const QRect out = CombinedCellMaps::outputCellRect(
                        world->gridFormat(), QRect(settings.worldOrigin + cell->pos(), QSize(1, 1)));
            for (int y = out.top(); y <= out.bottom(); ++y) {
                for (int x = out.left(); x <= out.right(); ++x) {
                    if (seen.contains(qMakePair(x, y)))
                        continue;
                    seen.insert(qMakePair(x, y));
                    expected.append(point(x, y));
                }
            }
        }

        if (ctx.dryRun) {
            QJsonObject r;
            r.insert(L("dryRun"), true);
            r.insert(L("cells"), sourceCells);
            r.insert(L("outputCells"), expected);
            r.insert(L("skippedNoMap"), skipped);
            r.insert(L("exportDir"), native(settings.exportDir));
            return r;
        }

        if (settings != world->getGenerateLotsSettings())
            worldDoc->changeGenerateLotsSettings(settings);

        if (holes == QLatin1String("nearest"))
            manager->setHoleFillMode(LotFilesManager256::FillHolesWithNearestTile);
        else if (holes == QLatin1String("tile"))
            manager->setHoleFillMode(LotFilesManager256::FillHolesWithSpecificTile, fillTile);
        else
            manager->setHoleFillMode(LotFilesManager256::ReportHoles);

        const QHash<QString, QDateTime> before = snapshotFiles(settings.exportDir);
        QEventLoop loop;
        bool finished = false;
        QMetaObject::Connection connection = QObject::connect(
                    manager, &LotFilesManager256::generationFinished, &loop, [&]() {
            finished = true;
            loop.quit();
        });
        bool started = false;
        QString closed;
        runWithoutDialogs([&]() {
            started = manager->generateCells(worldDoc, cells);
            if (started && !finished)
                loop.exec();
        }, &closed);
        QObject::disconnect(connection);
        if (!started) {
            const QString error = manager->errorString();
            throw Error(InternalError, error.isEmpty() ? QStringLiteral("Lot generation did not start") : error);
        }

        QJsonArray files;
        const QHash<QString, QDateTime> after = snapshotFiles(settings.exportDir);
        QStringList written;
        for (auto it = after.constBegin(); it != after.constEnd(); ++it) {
            if (!before.contains(it.key()) || before.value(it.key()) != it.value())
                written += it.key();
        }
        written.sort(Qt::CaseInsensitive);
        for (const QString &f : written)
            files.append(native(f));

        QJsonArray outputCells;
        for (const QPoint &pt : manager->generatedCells256())
            outputCells.append(point(pt.x(), pt.y()));
        const LotFile::Stats &stats = manager->stats();
        QJsonObject statsJson;
        statsJson.insert(L("buildings"), int(stats.numBuildings));
        statsJson.insert(L("rooms"), int(stats.numRooms));
        statsJson.insert(L("roomRects"), int(stats.numRoomRects));
        statsJson.insert(L("roomObjects"), int(stats.numRoomObjects));
        const QStringList failures = manager->failureMessages();

        QJsonObject r;
        r.insert(L("ok"), failures.isEmpty());
        r.insert(L("cells"), sourceCells);
        r.insert(L("outputCells"), outputCells);
        r.insert(L("skippedNoMap"), skipped);
        r.insert(L("exportDir"), native(settings.exportDir));
        r.insert(L("files"), files);
        r.insert(L("failures"), QJsonArray::fromStringList(failures));
        r.insert(L("stats"), statsJson);
        if (!closed.isEmpty())
            r.insert(L("closedDialog"), closed);
        return r;
    });
}

} // namespace

PzBridge::Server *startWorldEdBridge(MainWindow *window)
{
    gWindow = window;
    Server *server = new Server(QStringLiteral("worlded"), 47803, window);
    server->setMainWindow(window);
    server->setUndoStackProvider([]() -> QUndoStack* {
        Document *doc = DocumentManager::instance()->currentDocument();
        return doc ? doc->undoStack() : nullptr;
    });
    server->setCaptureProvider(captureView);
    server->setInfoProvider([]() {
        QJsonObject o;
        WorldDocument *worldDoc = worldOf(DocumentManager::instance()->currentDocument());
        o.insert(QStringLiteral("activeDoc"), worldDoc ? native(worldDoc->fileName()) : QString());
        o.insert(QStringLiteral("docCount"), DocumentManager::instance()->documentCount());
        return o;
    });
    registerMethods(server);
    if (!server->start())
        return server;
    Dock *dock = new Dock(server, window);
    window->addDockWidget(Qt::RightDockWidgetArea, dock);
    return server;
}
