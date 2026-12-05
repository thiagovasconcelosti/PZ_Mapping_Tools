#include "worldedbridge.h"

#include "pzbridgedock.h"
#include "pzbridgeserver.h"
#include "worldedbridgeexports.h"
#include "worldedpathsbridge.h"

#include "basegraphicsscene.h"
#include "basegraphicsview.h"
#include "bmpblender.h"
#include "bmptotmx.h"
#include "tmxtobmp.h"
#include "celldocument.h"
#include "cellscene.h"
#include "colorbutton.h"
#include "defaultsfile.h"
#include "document.h"
#include "documentmanager.h"
#include "exportlotsprogressdialog.h"
#include "loadingdialog.h"
#include "lotfilesmanager256.h"
#include "luawriter.h"
#include "mainwindow.h"
#include "mapimagemanager.h"
#include "mapmanager.h"
#include "pngbuildingdialog.h"
#include "pngzonesdialog.h"
#include "preferences.h"
#include "road.h"
#include "simplefile.h"
#include "streetnamesdock.h"
#include "tiledefinitionpaths.h"
#include "tilemetainfomgr.h"
#include "world.h"
#include "worldcell.h"
#include "worlddocument.h"
#include "worldobjectvalidation.h"
#include "worldconstants.h"
#include "worldscene.h"
#include "zoomable.h"

#include "BuildingEditor/buildingtiles.h"
#include "InGameMap/ingamemapfeaturegenerator.h"
#include "InGameMap/ingamemapimagedialog.h"
#include "InGameMap/ingamemapimagepyramidwindow.h"
#include "InGameMap/ingamemapwriter.h"

#include "layer.h"
#include "map.h"
#include "maprenderer.h"
#include "mapwriter.h"
#include "tile.h"
#include "tilelayer.h"
#include "tileset.h"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QColor>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QScopedPointer>
#include <QSet>
#include <QTimer>
#include <QUndoCommand>
#include <QUndoStack>

#include <algorithm>
#include <functional>

using namespace PzBridge;

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

MainWindow *gWindow = nullptr;
bool gFollowEdits = true;

DocumentManager *docs() { return DocumentManager::instance(); }

WorldDocument *worldDocOf(Document *doc)
{
    if (!doc)
        return nullptr;
    if (CellDocument *cellDoc = doc->asCellDocument())
        return cellDoc->worldDocument();
    return doc->asWorldDocument();
}

WorldDocument *currentWorldDoc()
{
    return worldDocOf(docs()->currentDocument());
}

WorldDocument *requireWorld()
{
    WorldDocument *doc = currentWorldDoc();
    if (!doc)
        throw Error(NoDocument, QStringLiteral("No world is open in WorldEd"));
    return doc;
}

QJsonObject ok()
{
    QJsonObject r;
    r.insert(L("ok"), true);
    return r;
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

QJsonObject dryRunResult(const QString &what, const QJsonObject &extra = QJsonObject())
{
    QJsonObject r = extra;
    r.insert(L("dryRun"), true);
    r.insert(L("would"), what);
    return r;
}

QString nativePath(const QString &path)
{
    return QDir::toNativeSeparators(path);
}

QString absolutePath(const QJsonObject &p, const char *key)
{
    const QString path = stringParam(p, key).trimmed();
    if (path.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must not be empty").arg(L(key)));
    if (QDir::isRelativePath(QDir::fromNativeSeparators(path)))
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be an absolute path: %2").arg(L(key), path));
    return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

QString optionalAbsolutePath(const QJsonObject &p, const char *key)
{
    const QJsonValue v = p.value(L(key));
    if (v.isUndefined() || v.isNull() || (v.isString() && v.toString().trimmed().isEmpty()))
        return QString();
    return absolutePath(p, key);
}

// ---- dialogs

struct ClosedDialog
{
    QString title;
    QString text;
    QStringList items;
};

QJsonArray closedJson(const QList<ClosedDialog> &closed)
{
    QJsonArray a;
    for (const ClosedDialog &c : closed) {
        QJsonObject o;
        o.insert(L("title"), c.title);
        o.insert(L("text"), c.text);
        if (!c.items.isEmpty())
            o.insert(L("items"), QJsonArray::fromStringList(c.items));
        a.append(o);
    }
    return a;
}

QString closedText(const QList<ClosedDialog> &closed)
{
    QStringList parts;
    for (const ClosedDialog &c : closed) {
        QString s = c.title;
        if (!c.text.isEmpty())
            s += QStringLiteral(": ") + c.text;
        if (!c.items.isEmpty())
            s += QStringLiteral("\n") + c.items.join(QLatin1Char('\n'));
        parts << s;
    }
    return parts.join(QStringLiteral("\n"));
}

bool isProgressWidget(QWidget *w)
{
    return qobject_cast<QProgressDialog*>(w) || qobject_cast<ExportLotsProgressDialog*>(w)
            || dynamic_cast<PZTools::LoadingDialog*>(w);
}

// Closes every modal dialog that opens while it lives (message boxes,
// prompts, failure lists) and keeps what they said. Progress windows are left
// alone so long jobs keep running. A dialog is rejected, never accepted.
class DialogGuard
{
public:
    explicit DialogGuard(QList<ClosedDialog> *log)
        : mLog(log)
    {
        mTimer.setInterval(50);
        QObject::connect(&mTimer, &QTimer::timeout, [this]() { poll(); });
        mTimer.start();
    }

    ~DialogGuard() { mTimer.stop(); }

    std::function<void(const ClosedDialog &)> onClosed;

private:
    void poll()
    {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal || isProgressWidget(modal))
            return;
        ClosedDialog c;
        c.title = modal->windowTitle();
        if (QMessageBox *box = qobject_cast<QMessageBox*>(modal)) {
            QStringList parts;
            parts << box->text();
            if (!box->informativeText().isEmpty())
                parts << box->informativeText();
            if (!box->detailedText().isEmpty())
                parts << box->detailedText();
            c.text = parts.join(QLatin1Char('\n'));
        } else {
            QStringList labels;
            for (QLabel *label : modal->findChildren<QLabel*>()) {
                if (!label->text().isEmpty())
                    labels << label->text();
            }
            c.text = labels.join(QLatin1Char('\n'));
            for (QListWidget *list : modal->findChildren<QListWidget*>()) {
                for (int i = 0; i < list->count(); ++i)
                    c.items << list->item(i)->text();
            }
        }
        if (mLog)
            mLog->append(c);
        if (QDialog *dialog = qobject_cast<QDialog*>(modal))
            dialog->reject();
        else
            modal->close();
        if (onClosed)
            onClosed(c);
    }

    QList<ClosedDialog> *mLog;
    QTimer mTimer;
};

template <typename F>
void runWithoutDialogs(F f, QList<ClosedDialog> *closed)
{
    DialogGuard guard(closed);
    f();
}

// ---- undo for files written on disk (TMX, BMP)

struct FileVersion
{
    QString path;
    bool existed = false;
    QByteArray before;
    QByteArray after;
};

bool writeFileBytes(const QString &path, const QByteArray &bytes, QString *error = nullptr)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    file.write(bytes);
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

void fileContentsChanged(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("tmx") && suffix != QLatin1String("tbx"))
        MapImageManager::instance()->reloadImageFile(path);
}

// Undo/redo rewrites the files with their old/new bytes. The first redo
// (on push) does the write.
class FileContentsCommand : public QUndoCommand
{
public:
    FileContentsCommand(const QString &text, const QVector<FileVersion> &files)
        : QUndoCommand(text)
        , mFiles(files)
    {
    }

    void undo() override
    {
        for (const FileVersion &f : mFiles) {
            if (f.existed)
                writeFileBytes(f.path, f.before);
            else
                QFile::remove(f.path);
            fileContentsChanged(f.path);
        }
    }

    void redo() override
    {
        for (const FileVersion &f : mFiles) {
            writeFileBytes(f.path, f.after);
            fileContentsChanged(f.path);
        }
    }

private:
    QVector<FileVersion> mFiles;
};

// Street names live in their dock (streets.xml); this records an edit on
// the world's undo stack so undo.undo reverts it like any other change.
class StreetNamesCommand : public QUndoCommand
{
public:
    StreetNamesCommand(StreetNamesDock *dock, const QVector<StreetNameRecord> &before,
                       const QVector<StreetNameRecord> &after, int selected, const QString &text)
        : QUndoCommand(text)
        , mDock(dock)
        , mBefore(before)
        , mAfter(after)
        , mSelected(selected)
    {
    }

    void undo() override
    {
        if (mDock)
            mDock->applySnapshot(mBefore, -1);
    }

    void redo() override
    {
        if (mDock)
            mDock->applySnapshot(mAfter, mSelected);
    }

private:
    QPointer<StreetNamesDock> mDock;
    QVector<StreetNameRecord> mBefore;
    QVector<StreetNameRecord> mAfter;
    int mSelected;
};

// ---- parameters

QPoint pointValue(const QJsonValue &v, const QString &what)
{
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() == 2 && a.at(0).isDouble() && a.at(1).isDouble())
            return QPoint(a.at(0).toInt(), a.at(1).toInt());
    } else if (v.isObject()) {
        const QJsonObject o = v.toObject();
        if (o.value(L("x")).isDouble() && o.value(L("y")).isDouble())
            return QPoint(o.value(L("x")).toInt(), o.value(L("y")).toInt());
    }
    throw Error(InvalidParams, QStringLiteral("%1 must be [x,y] or {x,y}").arg(what));
}

QPoint cellParam(const QJsonObject &p, const char *key = "cell")
{
    const QJsonValue v = p.value(L(key));
    if (v.isUndefined() || v.isNull())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' ([x,y] cell coordinates) is required").arg(L(key)));
    return pointValue(v, QStringLiteral("Parameter '%1'").arg(L(key)));
}

WorldCell *requireCell(World *world, const QPoint &pos)
{
    WorldCell *cell = world->cellAt(pos);
    if (!cell)
        throw Error(OutOfBounds, QStringLiteral("Cell %1,%2 is outside the world (%3x%4 cells)")
                    .arg(pos.x()).arg(pos.y()).arg(world->width()).arg(world->height()));
    return cell;
}

QList<WorldCell*> cellsParam(World *world, const QJsonObject &p, const char *key, bool *all)
{
    QList<WorldCell*> cells;
    const QJsonValue v = p.value(L(key));
    *all = v.isUndefined() || v.isNull() || (v.isString() && v.toString() == QLatin1String("all"));
    if (*all)
        return cells;
    if (!v.isArray())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be \"all\" or a list of [x,y]").arg(L(key)));
    for (const QJsonValue &c : v.toArray()) {
        WorldCell *cell = requireCell(world, pointValue(c, QStringLiteral("Each entry of '%1'").arg(L(key))));
        if (!cells.contains(cell))
            cells << cell;
    }
    if (cells.isEmpty())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' is empty").arg(L(key)));
    return cells;
}

QStringList stringListParam(const QJsonObject &p, const char *key)
{
    const QJsonValue v = p.value(L(key));
    QStringList r;
    if (v.isUndefined() || v.isNull())
        return r;
    if (v.isString()) {
        for (const QString &s : v.toString().split(QRegularExpression(QStringLiteral("[,\\s]+")), Qt::SkipEmptyParts))
            r << s;
        return r;
    }
    if (!v.isArray())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be a string or a list of strings").arg(L(key)));
    for (const QJsonValue &s : v.toArray()) {
        if (!s.isString())
            throw Error(InvalidParams, QStringLiteral("Parameter '%1' must contain strings").arg(L(key)));
        r << s.toString();
    }
    return r;
}

QColor colorParam(const QJsonObject &p, const char *key)
{
    const QString s = stringParam(p, key);
    const QColor c(s);
    if (!c.isValid())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' is not a color (use #rrggbb): %2").arg(L(key), s));
    return c;
}

// ---- json

QString geometryName(const WorldCellObject *obj)
{
    switch (obj->geometryType()) {
    case ObjectGeometryType::Point: return L("point");
    case ObjectGeometryType::Polygon: return L("polygon");
    case ObjectGeometryType::Polyline: return L("polyline");
    default: return L("rect");
    }
}

QJsonArray cellPos(const WorldCell *cell)
{
    return QJsonArray{cell->x(), cell->y()};
}

QJsonObject lotJson(WorldCellLot *lot, int index)
{
    QJsonObject o;
    o.insert(L("cell"), cellPos(lot->cell()));
    o.insert(L("index"), index);
    o.insert(L("path"), nativePath(lot->mapName()));
    o.insert(L("x"), lot->x());
    o.insert(L("y"), lot->y());
    o.insert(L("level"), lot->level());
    o.insert(L("w"), lot->width());
    o.insert(L("h"), lot->height());
    return o;
}

QJsonObject propertiesJson(const PropertyHolder *ph)
{
    QJsonObject o;
    for (Property *p : ph->properties()) {
        if (p->mDefinition)
            o.insert(p->mDefinition->mName, p->mValue);
    }
    return o;
}

QJsonObject objectJson(WorldCellObject *obj, int index)
{
    QJsonObject o;
    o.insert(L("cell"), cellPos(obj->cell()));
    o.insert(L("index"), index);
    o.insert(L("name"), obj->name());
    o.insert(L("type"), obj->type() ? obj->type()->name() : QString());
    o.insert(L("group"), obj->group() ? obj->group()->name() : QString());
    o.insert(L("level"), obj->level());
    o.insert(L("geometry"), geometryName(obj));
    o.insert(L("x"), obj->x());
    o.insert(L("y"), obj->y());
    o.insert(L("w"), obj->width());
    o.insert(L("h"), obj->height());
    if (!obj->isRectangle()) {
        QJsonArray pts;
        for (const WorldCellObjectPoint &pt : obj->points())
            pts.append(QJsonArray{pt.x, pt.y});
        o.insert(L("points"), pts);
        if (obj->isPolyline())
            o.insert(L("lineWidth"), obj->polylineWidth());
    }
    o.insert(L("properties"), propertiesJson(obj));
    QJsonArray templates;
    for (PropertyTemplate *pt : obj->templates())
        templates.append(pt->mName);
    if (!templates.isEmpty())
        o.insert(L("templates"), templates);
    return o;
}

QJsonObject roadJson(Road *road, int index)
{
    QJsonObject o;
    o.insert(L("index"), index);
    o.insert(L("x1"), road->x1());
    o.insert(L("y1"), road->y1());
    o.insert(L("x2"), road->x2());
    o.insert(L("y2"), road->y2());
    o.insert(L("width"), road->width());
    o.insert(L("tile"), road->tileName());
    o.insert(L("lines"), road->trafficLines() ? road->trafficLines()->name : QString());
    return o;
}

QJsonObject cellJson(WorldCell *cell, bool details)
{
    QJsonObject o;
    o.insert(L("x"), cell->x());
    o.insert(L("y"), cell->y());
    const QPoint display = cell->displayPos();
    o.insert(L("gameCell"), QJsonArray{display.x(), display.y()});
    o.insert(L("map"), nativePath(cell->mapFilePath()));
    if (!cell->mapFilePath().isEmpty())
        o.insert(L("mapExists"), QFileInfo::exists(cell->mapFilePath()));
    o.insert(L("lotCount"), cell->lots().size());
    o.insert(L("objectCount"), cell->objects().size());
    o.insert(L("inGameMapFeatures"), cell->inGameMap().features().size());
    if (details) {
        QJsonArray lots;
        for (int i = 0; i < cell->lots().size(); ++i)
            lots.append(lotJson(cell->lots().at(i), i));
        o.insert(L("lots"), lots);
        QJsonArray objects;
        for (int i = 0; i < cell->objects().size(); ++i)
            objects.append(objectJson(cell->objects().at(i), i));
        o.insert(L("objects"), objects);
        o.insert(L("properties"), propertiesJson(cell));
    }
    return o;
}

QJsonObject worldInfo(WorldDocument *doc)
{
    World *world = doc->world();
    QJsonObject o;
    o.insert(L("path"), nativePath(doc->fileName()));
    o.insert(L("modified"), doc->isModified());
    o.insert(L("width"), world->width());
    o.insert(L("height"), world->height());
    o.insert(L("gridFormat"), worldGridFormatName(world->gridFormat()));
    o.insert(L("cellSize"), world->cellSize());
    const GenerateLotsSettings &gls = world->getGenerateLotsSettings();
    o.insert(L("worldOrigin"), QJsonArray{gls.worldOrigin.x(), gls.worldOrigin.y()});
    QJsonObject lots;
    lots.insert(L("exportDir"), nativePath(gls.exportDir));
    lots.insert(L("zombieSpawnMap"), nativePath(gls.zombieSpawnMap));
    lots.insert(L("tileDefFolder"), nativePath(gls.tileDefFolder));
    lots.insert(L("threads"), gls.numberOfThreads);
    o.insert(L("generateLots"), lots);
    int mapped = 0, lotCount = 0, objectCount = 0;
    for (WorldCell *cell : world->cells()) {
        if (!cell->mapFilePath().isEmpty())
            ++mapped;
        lotCount += cell->lots().size();
        objectCount += cell->objects().size();
    }
    o.insert(L("cellsWithMap"), mapped);
    o.insert(L("lots"), lotCount);
    o.insert(L("objects"), objectCount);
    o.insert(L("roads"), world->roads().size());
    o.insert(L("bmps"), world->bmps().size());
    QJsonArray types;
    for (ObjectType *ot : world->objectTypes()) {
        if (!ot->isNull())
            types.append(ot->name());
    }
    o.insert(L("objectTypes"), types);
    QJsonArray groups;
    for (WorldObjectGroup *og : world->objectGroups()) {
        if (og->isNull())
            continue;
        QJsonObject g;
        g.insert(L("name"), og->name());
        g.insert(L("color"), og->color().name());
        g.insert(L("defaultType"), og->type() ? og->type()->name() : QString());
        groups.append(g);
    }
    o.insert(L("objectGroups"), groups);
    QJsonArray defs;
    for (PropertyDef *pd : world->propertyDefinitions())
        defs.append(pd->mName);
    o.insert(L("propertyDefinitions"), defs);
    QJsonArray templates;
    for (PropertyTemplate *pt : world->propertyTemplates())
        templates.append(pt->mName);
    o.insert(L("templates"), templates);
    return o;
}

// ---- view

void centerOnCell(WorldDocument *worldDoc, int cellX, int cellY)
{
    Document *doc = docs()->currentDocument();
    if (!doc || worldDocOf(doc) != worldDoc || !doc->view())
        return;
    BaseGraphicsView *view = doc->view();
    BaseGraphicsScene *scene = view->scene();
    if (!scene)
        return;
    if (WorldScene *ws = scene->asWorldScene())
        view->centerOn(ws->cellToPixelCoords(cellX + 0.5, cellY + 0.5));
}

void followCell(WorldDocument *worldDoc, WorldCell *cell)
{
    if (!gFollowEdits || !cell)
        return;
    centerOnCell(worldDoc, cell->x(), cell->y());
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
}

QImage captureView(const QJsonObject &p)
{
    Document *doc = docs()->currentDocument();
    if (!doc || !doc->view())
        return gWindow ? gWindow->grab().toImage() : QImage();
    BaseGraphicsView *view = doc->view();
    if (p.contains(L("x")) && p.contains(L("y")) && view->scene()) {
        const qreal x = p.value(L("x")).toDouble(), y = p.value(L("y")).toDouble();
        if (WorldScene *ws = view->scene()->asWorldScene())
            view->centerOn(ws->cellToPixelCoords(x + 0.5, y + 0.5));
        else if (CellScene *cs = view->scene()->asCellScene())
            view->centerOn(cs->renderer()->tileToPixelCoords(x, y, p.value(L("level")).toInt(0)));
    }
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 50);
    return view->viewport()->grab().toImage();
}

// ---- object types and groups

ObjectType *requireObjectType(World *world, const QString &name)
{
    ObjectType *ot = world->objectTypes().find(name);
    if (!ot || ot->isNull())
        throw Error(NotFound, QStringLiteral("Unknown object type '%1'. Known: %2")
                    .arg(name, world->objectTypes().names().join(QStringLiteral(", "))));
    return ot;
}

WorldObjectGroup *requireObjectGroup(World *world, const QString &name)
{
    WorldObjectGroup *og = world->objectGroups().find(name);
    if (!og)
        throw Error(NotFound, QStringLiteral("Unknown object group '%1'. Known: %2")
                    .arg(name, world->objectGroups().names().join(QStringLiteral(", "))));
    return og;
}

WorldObjectGroup *defaultGroupForType(World *world, ObjectType *ot)
{
    if (WorldObjectGroup *og = world->objectGroups().find(ot->name()))
        return og;
    for (WorldObjectGroup *og : world->objectGroups()) {
        if (og->type() == ot)
            return og;
    }
    return world->nullObjectGroup();
}

PropertyDef *ensurePropertyDef(WorldDocument *doc, const QString &name, bool dryRun)
{
    if (PropertyDef *pd = doc->world()->propertyDefinition(name))
        return pd;
    if (dryRun)
        return nullptr;
    doc->addPropertyDefinition(new PropertyDef(name, QString(), QString(), nullptr));
    return doc->world()->propertyDefinition(name);
}

WorldCellObjectPoints pointsParam(const QJsonValue &v, int minPoints)
{
    if (!v.isArray())
        throw Error(InvalidParams, QStringLiteral("'points' must be a list of [x,y]"));
    WorldCellObjectPoints points;
    for (const QJsonValue &pt : v.toArray()) {
        const QPoint q = pointValue(pt, QStringLiteral("Each point"));
        points += WorldCellObjectPoint(q.x(), q.y());
    }
    if (points.size() < minPoints)
        throw Error(InvalidParams, QStringLiteral("Need at least %1 points").arg(minPoints));
    return points;
}

void checkCellRect(World *world, const QRectF &r)
{
    const int cs = world->cellSize();
    if (r.width() <= 0 || r.height() <= 0)
        throw Error(InvalidParams, QStringLiteral("w and h must be positive"));
    if (r.left() < 0 || r.top() < 0 || r.right() > cs || r.bottom() > cs)
        throw Error(OutOfBounds, QStringLiteral("Rect %1,%2 %3x%4 is outside the cell (0..%5)")
                    .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()).arg(cs));
}

void checkCellPoints(World *world, const WorldCellObjectPoints &points)
{
    const int cs = world->cellSize();
    for (const WorldCellObjectPoint &pt : points) {
        if (pt.x < 0 || pt.y < 0 || pt.x > cs || pt.y > cs)
            throw Error(OutOfBounds, QStringLiteral("Point %1,%2 is outside the cell (0..%3)")
                        .arg(pt.x).arg(pt.y).arg(cs));
    }
}

int levelParam(const QJsonObject &p, int defaultValue)
{
    const int level = intParam(p, "level", defaultValue);
    if (level < -32 || level > 32)
        throw Error(OutOfBounds, QStringLiteral("level must be between -32 and 32"));
    return level;
}

WorldCellObject *requireObject(WorldCell *cell, int index)
{
    if (index < 0 || index >= cell->objects().size())
        throw Error(NotFound, QStringLiteral("Cell %1,%2 has no object #%3 (it has %4)")
                    .arg(cell->x()).arg(cell->y()).arg(index).arg(cell->objects().size()));
    return cell->objects().at(index);
}

WorldCellLot *requireLot(WorldCell *cell, int index)
{
    if (index < 0 || index >= cell->lots().size())
        throw Error(NotFound, QStringLiteral("Cell %1,%2 has no lot #%3 (it has %4)")
                    .arg(cell->x()).arg(cell->y()).arg(index).arg(cell->lots().size()));
    return cell->lots().at(index);
}

Road *requireRoad(World *world, int index)
{
    if (index < 0 || index >= world->roads().size())
        throw Error(NotFound, QStringLiteral("No road #%1 (the world has %2)").arg(index).arg(world->roads().size()));
    return world->roads().at(index);
}

QString mapPathParam(const QJsonObject &p, const char *key, bool allowTbx)
{
    const QString path = absolutePath(p, key);
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QLatin1String("tmx") && !(allowTbx && suffix == QLatin1String("tbx")))
        throw Error(InvalidParams, QStringLiteral("'%1' must be a %2 file: %3")
                    .arg(L(key), allowTbx ? L(".tmx or .tbx") : L(".tmx"), path));
    if (!QFileInfo(path).isFile())
        throw Error(NotFound, QStringLiteral("File not found: %1").arg(nativePath(path)));
    return QFileInfo(path).canonicalFilePath();
}

// ---- roads

TrafficLines *linesParam(const QString &name)
{
    RoadTemplates *templates = RoadTemplates::instance();
    if (name.isEmpty())
        return templates->nullTrafficLines();
    TrafficLines *lines = templates->findLines(name);
    if (!lines || lines == templates->nullTrafficLines()) {
        QStringList names;
        for (TrafficLines *l : templates->trafficLines())
            names << l->name;
        throw Error(NotFound, QStringLiteral("Unknown traffic lines '%1'. Known: %2").arg(name, names.join(L(", "))));
    }
    return lines;
}

void checkRoad(World *world, const QPoint &a, const QPoint &b, int width)
{
    if (width <= 0 || width > 64)
        throw Error(InvalidParams, QStringLiteral("width must be 1..64"));
    if (a == b)
        throw Error(InvalidParams, QStringLiteral("Road start and end are the same point"));
    if (a.x() != b.x() && a.y() != b.y())
        throw Error(InvalidParams, QStringLiteral("Roads are straight: x1 == x2 (north-south) or y1 == y2 (west-east)"));
    const QRect bounds(0, 0, world->width() * world->cellSize(), world->height() * world->cellSize());
    if (!bounds.contains(a) || !bounds.contains(b))
        throw Error(OutOfBounds, QStringLiteral("Road %1,%2 -> %3,%4 is outside the world (0..%5 x 0..%6 squares)")
                    .arg(a.x()).arg(a.y()).arg(b.x()).arg(b.y()).arg(bounds.width()).arg(bounds.height()));
}

void checkRoadTile(const QString &tile)
{
    if (!tile.isEmpty() && !BuildingEditor::BuildingTilesMgr::legalTileName(tile))
        throw Error(InvalidParams, QStringLiteral("Invalid tile name '%1' (expected tileset_index)").arg(tile));
}

// ---- BMP

struct BmpRuleInfo
{
    QRgb color;
    int bitmap;
    QString label;
};

QString rulesFilePath(World *world)
{
    QString path = world->getBMPToTMXSettings().rulesFile;
    if (path.isEmpty() || !QFileInfo::exists(path))
        path = BMPToTMX::instance()->defaultRulesFile();
    return path;
}

BmpRuleInfo findBmpRule(World *world, const QString &name)
{
    Tiled::Internal::BmpRulesFile file;
    const QString path = rulesFilePath(world);
    if (!file.read(path))
        throw Error(NotFound, QStringLiteral("Could not read %1: %2").arg(nativePath(path), file.errorString()));
    QStringList aliasNames;
    for (Tiled::BmpAlias *alias : file.aliases()) {
        if (alias->name.compare(name, Qt::CaseInsensitive) == 0 || alias->tiles.contains(name))
            aliasNames << alias->name;
    }
    QStringList labels;
    for (Tiled::BmpRule *rule : file.rules()) {
        if (rule->obsolete)
            continue;
        if (!rule->label.isEmpty() && !labels.contains(rule->label))
            labels << rule->label;
        bool match = rule->label.compare(name, Qt::CaseInsensitive) == 0 || rule->tileChoices.contains(name);
        for (const QString &a : aliasNames)
            match = match || rule->tileChoices.contains(a);
        if (match) {
            BmpRuleInfo info;
            info.color = rule->color;
            info.bitmap = rule->bitmapIndex;
            info.label = rule->label;
            return info;
        }
    }
    throw Error(NotFound, QStringLiteral("No rule in %1 matches '%2' (label, alias or tile). Labels: %3")
                .arg(nativePath(path), name, labels.join(L(", "))));
}

WorldBMP *bmpForCell(World *world, WorldCell *cell)
{
    for (WorldBMP *bmp : world->bmps()) {
        if (bmp->bounds().contains(cell->pos()))
            return bmp;
    }
    return nullptr;
}

QString vegetationPath(const QString &groundPath)
{
    const QFileInfo info(groundPath);
    return info.absoluteDir().filePath(info.completeBaseName() + QLatin1String("_veg.") + info.suffix());
}

QByteArray imageFormatForPath(const QString &path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("png"))
        return QByteArray("PNG");
    return QByteArray("BMP");
}

// ---- Tiles From -> To

struct FromToRule
{
    QStringList layers;
    QStringList from;
    QStringList to;
};

QList<FromToRule> readFromToFile(const QString &fileName)
{
    SimpleFile simple;
    if (!simple.read(fileName))
        throw Error(InvalidParams, QStringLiteral("Could not read %1: %2").arg(nativePath(fileName), simple.errorString()));
    QList<FromToRule> rules;
    for (SimpleFileBlock b : simple.blocks) {
        if (b.name != QLatin1String("fromto"))
            continue;
        SimpleFileKeyValue kv;
        FromToRule rule;
        if (b.keyValue("layers", kv))
            rule.layers = kv.values();
        if (b.keyValue("from", kv))
            rule.from = kv.values();
        if (b.keyValue("to", kv))
            rule.to = kv.values();
        if (rule.layers.isEmpty() || rule.from.isEmpty() || rule.to.isEmpty())
            throw Error(InvalidParams, QStringLiteral("%1 line %2: missing layers/from/to").arg(nativePath(fileName)).arg(b.lineNumber));
        rules << rule;
    }
    if (rules.isEmpty())
        throw Error(InvalidParams, QStringLiteral("%1 has no fromto blocks").arg(nativePath(fileName)));
    return rules;
}

Tiled::Tile *resolveTile(Tiled::Map *map, QHash<QString, Tiled::Tileset*> &byName, const QString &tileName, QString *error)
{
    QString tilesetName;
    int tileId = -1;
    if (!BuildingEditor::BuildingTilesMgr::parseTileName(tileName, tilesetName, tileId)) {
        *error = QStringLiteral("Invalid tile name '%1'").arg(tileName);
        return nullptr;
    }
    if (Tiled::Tileset *ts = byName.value(tilesetName)) {
        if (Tiled::Tile *tile = ts->tileAt(tileId))
            return tile;
    }
    if (Tiled::Tileset *ts = Tiled::TileMetaInfoMgr::instance()->tileset(tilesetName)) {
        Tiled::TileMetaInfoMgr::instance()->loadTilesets(QList<Tiled::Tileset*>() << ts);
        if (Tiled::Tile *tile = ts->tileAt(tileId)) {
            if (!map->tilesets().contains(ts))
                map->addTileset(ts);
            byName.insert(tilesetName, ts);
            return tile;
        }
    }
    *error = QStringLiteral("Tileset '%1' (tile %2) is not in Tilesets.txt or the map").arg(tilesetName, tileName);
    return nullptr;
}

// ---- lot generation

struct GenerateOutcome
{
    bool started = false;
    bool finished = false;
    bool timedOut = false;
    QString error;
    QString summary;
    QStringList failures;
    QList<ClosedDialog> dialogs;
};

GenerateOutcome runLotGeneration(WorldDocument *doc, LotFilesManager256::GenerateMode mode, int timeoutSec)
{
    GenerateOutcome out;
    LotFilesManager256 *manager = LotFilesManager256::instance();
    QEventLoop loop;
    DialogGuard guard(&out.dialogs);
    guard.onClosed = [&](const ClosedDialog &c) {
        if (!c.items.isEmpty())
            out.failures += c.items;
        if (c.title == QLatin1String("Generate Lot Files")) {
            out.finished = true;
            out.summary = c.text;
            loop.quit();
        }
    };
    out.started = manager->generateWorld(doc, mode);
    if (!out.started) {
        out.error = manager->errorString();
        if (out.error.isEmpty())
            out.error = closedText(out.dialogs);
        if (out.error.isEmpty())
            out.error = QStringLiteral("Lot generation did not start");
        return out;
    }
    QTimer timeout;
    timeout.setSingleShot(true);
    bool cancelled = false;
    QObject::connect(&timeout, &QTimer::timeout, [&]() {
        if (cancelled) {
            loop.quit();
            return;
        }
        // Ask the job to stop, then give it a minute to wind down.
        cancelled = true;
        out.timedOut = true;
        for (QWidget *w : QApplication::topLevelWidgets()) {
            if (ExportLotsProgressDialog *d = qobject_cast<ExportLotsProgressDialog*>(w))
                emit d->cancelled();
        }
        timeout.start(60 * 1000);
    });
    timeout.start(qMax(10, timeoutSec) * 1000);
    if (!out.finished)
        loop.exec();
    return out;
}

QStringList filesWrittenSince(const QString &dir, const QDateTime &since)
{
    QStringList files;
    if (dir.isEmpty() || !QDir(dir).exists())
        return files;
    QDirIterator it(dir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (it.fileInfo().lastModified() >= since)
            files << nativePath(it.filePath());
    }
    files.sort();
    return files;
}

void writeBlankSpawnMap(World *world, const QString &path)
{
    const int samples = world->geometry().chunksPerCell;
    QImage image(world->width() * samples, world->height() * samples, QImage::Format_RGB32);
    image.fill(Qt::black);
    QDir().mkpath(QFileInfo(path).absolutePath());
    if (!image.save(path))
        throw Error(InternalError, QStringLiteral("Could not write %1").arg(nativePath(path)));
}

// Applies the Generate Lots settings from params (one undo step) and checks
// what the export needs. Returns the settings to use.
GenerateLotsSettings prepareLotSettings(WorldDocument *doc, const QJsonObject &p, const QString &exportDirOverride,
                                        bool dryRun, QJsonObject *report)
{
    World *world = doc->world();
    GenerateLotsSettings s = world->getGenerateLotsSettings();
    const QString outDir = exportDirOverride.isEmpty() ? optionalAbsolutePath(p, "outDir") : exportDirOverride;
    if (!outDir.isEmpty())
        s.exportDir = outDir;
    if (s.exportDir.isEmpty())
        throw Error(InvalidParams, QStringLiteral("No lots folder: pass outDir (the world has none set)"));

    const QString spawnMap = optionalAbsolutePath(p, "zombieSpawnMap");
    if (!spawnMap.isEmpty())
        s.zombieSpawnMap = spawnMap;
    const bool createSpawnMap = boolParam(p, "createSpawnMap", false);
    if (s.zombieSpawnMap.isEmpty())
        throw Error(InvalidParams, QStringLiteral("No zombie spawn map: pass zombieSpawnMap (with createSpawnMap=true to write a blank one)"));
    if (!QFileInfo::exists(s.zombieSpawnMap)) {
        if (!createSpawnMap)
            throw Error(NotFound, QStringLiteral("Zombie spawn map not found: %1 (pass createSpawnMap=true to write a blank one)")
                        .arg(nativePath(s.zombieSpawnMap)));
        if (!dryRun)
            writeBlankSpawnMap(world, s.zombieSpawnMap);
        report->insert(L("createdSpawnMap"), nativePath(s.zombieSpawnMap));
    }

    const QString tileDefs = optionalAbsolutePath(p, "tileDefFolder");
    if (!tileDefs.isEmpty())
        s.tileDefFolder = tileDefs;
    if (s.tileDefFolder.isEmpty()) {
        const QString definitions = TileDefinitionPaths::gameFile(
                    Preferences::instance()->projectZomboidDirectory(), QStringLiteral("newtiledefinitions.tiles"));
        if (!definitions.isEmpty())
            s.tileDefFolder = QFileInfo(definitions).absolutePath();
    }
    if (p.contains(L("worldOrigin")))
        s.worldOrigin = pointValue(p.value(L("worldOrigin")), QStringLiteral("worldOrigin"));
    if (p.contains(L("threads")))
        s.numberOfThreads = qBound(1, intParam(p, "threads"), 16);
    if (p.contains(L("preservePlacedTrees")))
        s.preservePlacedTrees = boolParam(p, "preservePlacedTrees", false);
    if (p.contains(L("exportTextSources")))
        s.exportTextSources = boolParam(p, "exportTextSources", false);

    const QString holeTile = stringParam(p, "holeFillTile", QString());
    if (!holeTile.isEmpty()) {
        QString tilesetName;
        int index = -1;
        Tiled::Tileset *ts = nullptr;
        if (BuildingEditor::BuildingTilesMgr::parseTileName(holeTile, tilesetName, index))
            ts = Tiled::TileMetaInfoMgr::instance()->tileset(tilesetName);
        if (!ts || index < 0 || index >= ts->tileCount())
            throw Error(InvalidParams, QStringLiteral("holeFillTile '%1' is not an available tile").arg(holeTile));
    }

    report->insert(L("exportDir"), nativePath(s.exportDir));
    report->insert(L("zombieSpawnMap"), nativePath(s.zombieSpawnMap));
    report->insert(L("tileDefFolder"), nativePath(s.tileDefFolder));
    report->insert(L("worldOrigin"), QJsonArray{s.worldOrigin.x(), s.worldOrigin.y()});
    report->insert(L("threads"), s.numberOfThreads);
    if (!dryRun) {
        QDir().mkpath(s.exportDir);
        if (s != world->getGenerateLotsSettings())
            doc->changeGenerateLotsSettings(s);
    }
    return s;
}

void applyHoleFill(const QJsonObject &p)
{
    LotFilesManager256 *manager = LotFilesManager256::instance();
    const QString mode = stringParam(p, "fillHoles", QStringLiteral("report"));
    if (mode == QLatin1String("nearest"))
        manager->setHoleFillMode(LotFilesManager256::FillHolesWithNearestTile);
    else if (mode == QLatin1String("tile"))
        manager->setHoleFillMode(LotFilesManager256::FillHolesWithSpecificTile,
                                 stringParam(p, "holeFillTile", QStringLiteral("blends_natural_01_0")));
    else if (mode == QLatin1String("report"))
        manager->setHoleFillMode(LotFilesManager256::ReportHoles);
    else
        throw Error(InvalidParams, QStringLiteral("fillHoles must be report, nearest or tile"));
}

QJsonObject generateLots(WorldDocument *doc, const QJsonObject &p, const QString &exportDirOverride, Context &ctx)
{
    World *world = doc->world();
    bool all = true;
    const QList<WorldCell*> cells = cellsParam(world, p, "cells", &all);
    QList<WorldCell*> withMaps;
    for (WorldCell *cell : (all ? QList<WorldCell*>(world->cells().begin(), world->cells().end()) : cells)) {
        if (!cell->mapFilePath().isEmpty())
            withMaps << cell;
    }
    if (withMaps.isEmpty())
        throw Error(InvalidParams, QStringLiteral("No cell to export has a map (use cell.setMap first)"));
    QJsonObject report;
    const GenerateLotsSettings settings = prepareLotSettings(doc, p, exportDirOverride, ctx.dryRun, &report);
    report.insert(L("cells"), withMaps.size());
    if (ctx.dryRun)
        return dryRunResult(QStringLiteral("Generate lots for %1 cell(s) into %2").arg(withMaps.size()).arg(nativePath(settings.exportDir)), report);

    applyHoleFill(p);
    const QList<WorldCell*> oldSelection = doc->selectedCells();
    if (!all)
        doc->setSelectedCells(cells);
    const QDateTime start = QDateTime::currentDateTime().addSecs(-1);
    const GenerateOutcome out = runLotGeneration(doc, all ? LotFilesManager256::GenerateAll
                                                          : LotFilesManager256::GenerateSelected,
                                                 intParam(p, "timeoutSec", 3600));
    if (!all)
        doc->setSelectedCells(oldSelection);
    if (!out.started)
        throw Error(InternalError, QStringLiteral("Generate Lots failed: %1").arg(out.error),
                    QJsonObject{{L("dialogs"), closedJson(out.dialogs)}});
    report.insert(L("finished"), out.finished);
    report.insert(L("timedOut"), out.timedOut);
    report.insert(L("summary"), out.summary);
    report.insert(L("failures"), QJsonArray::fromStringList(out.failures));
    report.insert(L("files"), QJsonArray::fromStringList(filesWrittenSince(settings.exportDir, start)));
    if (!out.finished && !out.timedOut)
        report.insert(L("dialogs"), closedJson(out.dialogs));
    return report;
}

bool writeTextIfMissing(const QString &fileName, const QString &text, QStringList *written)
{
    if (QFileInfo::exists(fileName))
        return true;
    QByteArray bytes = text.toUtf8();
    if (!writeFileBytes(fileName, bytes))
        return false;
    *written << nativePath(fileName);
    return true;
}

bool writeMetadataText(const QString &fileName, const QString &text, bool overwrite, QStringList *written)
{
    if (!overwrite)
        return writeTextIfMissing(fileName, text, written);
    if (!writeFileBytes(fileName, text.toUtf8()))
        return false;
    *written << nativePath(fileName);
    return true;
}

int countSpawnPoints(World *world)
{
    int n = 0;
    for (int y = 0; y < world->height(); ++y) {
        for (int x = 0; x < world->width(); ++x) {
            for (WorldCellObject *obj : world->cellAt(x, y)->objects()) {
                if (obj->isSpawnPoint())
                    ++n;
            }
        }
    }
    return n;
}

// World bounds in squares, as Generate Lots places the world in the game.
QRect worldSquareBounds(World *world)
{
    const GenerateLotsSettings settings = world->getGenerateLotsSettings();
    const int cellSize = world->cellSize();
    return QRect(settings.worldOrigin.x() * cellSize, settings.worldOrigin.y() * cellSize,
                 world->width() * cellSize, world->height() * cellSize);
}

bool writeWorldPyramid(World *world, const QString &imagePath, const QString &outPath, QString *error)
{
    QImage image(imagePath);
    if (image.isNull()) {
        *error = QStringLiteral("Could not read %1").arg(nativePath(imagePath));
        return false;
    }
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    return InGameMapImagePyramidWindow::createPyramidZip(image, worldSquareBounds(world), outPath, error,
                                                        [](const QString &) {
        qApp->processEvents(QEventLoop::ExcludeUserInputEvents);
    });
}

void registerExportMethods(Server *s);

// ---- registration

void registerMethods(Server *s)
{
    // ---- documents
    s->addMethod(L("doc.list"), L("Open documents: worlds and the cells opened for editing."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        for (int i = 0; i < docs()->documentCount(); ++i) {
            Document *doc = docs()->documentAt(i);
            QJsonObject o;
            o.insert(L("index"), i);
            o.insert(L("active"), doc == docs()->currentDocument());
            if (CellDocument *cd = doc->asCellDocument()) {
                o.insert(L("kind"), L("cell"));
                o.insert(L("cell"), cellPos(cd->cell()));
                o.insert(L("world"), nativePath(cd->worldDocument()->fileName()));
            } else {
                o.insert(L("kind"), L("world"));
                o.insert(L("path"), nativePath(doc->fileName()));
                o.insert(L("modified"), doc->isModified());
            }
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("documents"), list);
        return r;
    });

    s->addMethod(L("doc.activate"), L("Switch to an open document by index (from doc.list) or world path."), false,
                 schemaObject(props({{"index", T("integer")}, {"path", T("string")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        int index = intParam(p, "index", -1);
        if (index < 0) {
            const QString path = absolutePath(p, "path");
            index = docs()->findDocument(path);
        }
        if (index < 0 || index >= docs()->documentCount())
            throw Error(NotFound, QStringLiteral("No such open document"));
        docs()->setCurrentDocument(index);
        return ok();
    });

    s->addMethod(L("doc.close"), L("Close a document (default the active one). Closing a world also closes its cells; "
                                   "refuses unsaved world changes unless force."), false,
                 schemaObject(props({{"index", T("integer", "Position in doc.list; default the active document")},
                                     {"force", T("boolean", "Close even with unsaved changes (they are lost)")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        int index = intParam(p, "index", -1);
        if (index < 0) {
            index = docs()->currentDocument() ? docs()->indexOf(docs()->currentDocument()) : -1;
            if (index < 0)
                throw Error(NoDocument, QStringLiteral("No document is open in WorldEd"));
        }
        if (index >= docs()->documentCount())
            throw Error(NotFound, QStringLiteral("No such open document"));
        Document *doc = docs()->documentAt(index);
        WorldDocument *worldDoc = worldDocOf(doc);
        const bool isCell = doc->asCellDocument() != nullptr;
        if (!isCell && doc->isModified() && !boolParam(p, "force", false))
            throw Error(Busy, QStringLiteral("Unsaved changes; save first (world.save) or pass force"));
        QJsonObject r;
        r.insert(L("kind"), isCell ? L("cell") : L("world"));
        if (isCell)
            r.insert(L("cell"), cellPos(doc->asCellDocument()->cell()));
        else
            r.insert(L("path"), nativePath(doc->fileName()));
        if (ctx.dryRun) {
            r.insert(L("dryRun"), true);
            return r;
        }
        const bool wasCurrent = doc == docs()->currentDocument();
        QList<ClosedDialog> closed;
        runWithoutDialogs([&]() { docs()->closeDocument(index); }, &closed);
        // Like the tab close button: closing the active cell goes back to its world.
        if (isCell && wasCurrent && worldDoc && docs()->indexOf(worldDoc) >= 0)
            docs()->setCurrentDocument(worldDoc);
        r.insert(L("closed"), true);
        r.insert(L("docCount"), docs()->documentCount());
        if (!closed.isEmpty())
            r.insert(L("dialogs"), closedJson(closed));
        return r;
    });

    // ---- world
    s->addMethod(L("world.new"), L("Create a world (grid of cells) and save it at path (.pzw)."), false,
                 schemaObject(props({{"path", T("string", "Absolute .pzw path")},
                                     {"width", T("integer", "Cells across")},
                                     {"height", T("integer", "Cells down")},
                                     {"gridFormat", T("string", "legacy-300 (default) or native-256")},
                                     {"overwrite", T("boolean")}}),
                              req({"path", "width", "height"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        QString path = absolutePath(p, "path");
        if (QFileInfo(path).suffix().compare(L("pzw"), Qt::CaseInsensitive) != 0)
            path += L(".pzw");
        const int width = intParam(p, "width"), height = intParam(p, "height");
        if (width < 1 || height < 1 || width > 1000 || height > 1000)
            throw Error(InvalidParams, QStringLiteral("width and height must be 1..1000 cells"));
        WorldGridFormat format;
        if (!worldGridFormatFromName(stringParam(p, "gridFormat", QString()), format))
            throw Error(InvalidParams, QStringLiteral("gridFormat must be legacy-300 or native-256"));
        if (QFileInfo::exists(path) && !boolParam(p, "overwrite", false))
            throw Error(InvalidParams, QStringLiteral("%1 exists (pass overwrite=true)").arg(nativePath(path)));
        if (docs()->findDocument(path) >= 0)
            throw Error(Busy, QStringLiteral("%1 is open; close it first").arg(nativePath(path)));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Create a %1x%2 %3 world at %4")
                                .arg(width).arg(height).arg(worldGridFormatName(format), nativePath(path)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        World *world = new World(width, height, format);
        DefaultsFile::newWorld(world);
        WorldDocument *doc = new WorldDocument(world);
        docs()->addDocument(doc);
        if (docs()->failedToAdd())
            throw Error(InternalError, QStringLiteral("WorldEd could not open the new world"));
        docs()->setCurrentDocument(doc);
        QList<ClosedDialog> closed;
        bool saved = false;
        runWithoutDialogs([&]() { saved = gWindow->saveFile(path); }, &closed);
        if (!saved)
            throw Error(InternalError, QStringLiteral("World created but not saved: %1").arg(closedText(closed)));
        QJsonObject r = worldInfo(doc);
        if (!closed.isEmpty())
            r.insert(L("dialogs"), closedJson(closed));
        return r;
    });

    s->addMethod(L("world.open"), L("Open a .pzw world (or switch to it if already open)."), false,
                 schemaObject(props({{"path", T("string")}}), req({"path"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        const QString path = absolutePath(p, "path");
        if (!QFileInfo(path).isFile())
            throw Error(NotFound, QStringLiteral("File not found: %1").arg(nativePath(path)));
        QList<ClosedDialog> closed;
        bool opened = false;
        runWithoutDialogs([&]() { opened = gWindow->openFile(path); }, &closed);
        if (!opened)
            throw Error(InternalError, QStringLiteral("Could not open %1: %2").arg(nativePath(path), closedText(closed)));
        QJsonObject r = worldInfo(requireWorld());
        if (!closed.isEmpty())
            r.insert(L("dialogs"), closedJson(closed));
        return r;
    });

    s->addMethod(L("world.save"), L("Save the active world, optionally to a new .pzw path. Also writes streets.xml and the Lua exports set in the world."), false,
                 schemaObject(props({{"path", T("string")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        QString path = optionalAbsolutePath(p, "path");
        if (path.isEmpty())
            path = doc->fileName();
        if (path.isEmpty())
            throw Error(InvalidParams, QStringLiteral("The world was never saved: pass path"));
        if (QFileInfo(path).suffix().compare(L("pzw"), Qt::CaseInsensitive) != 0)
            path += L(".pzw");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Save to %1").arg(nativePath(path)));
        if (worldDocOf(docs()->currentDocument()) != doc)
            docs()->setCurrentDocument(doc);
        QList<ClosedDialog> closed;
        bool saved = false;
        runWithoutDialogs([&]() { saved = gWindow->saveFile(path); }, &closed);
        if (!saved)
            throw Error(InternalError, QStringLiteral("Save failed: %1").arg(closedText(closed)));
        QJsonObject r;
        r.insert(L("path"), nativePath(doc->fileName()));
        if (!closed.isEmpty())
            r.insert(L("warnings"), closedJson(closed));
        return r;
    });

    s->addMethod(L("world.resize"), L("Resize the world grid (cells). Cells cut off keep their content in undo."), true,
                 schemaObject(props({{"width", T("integer")}, {"height", T("integer")}}), req({"width", "height"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        const int width = intParam(p, "width"), height = intParam(p, "height");
        if (width < 1 || height < 1 || width > 1000 || height > 1000)
            throw Error(InvalidParams, QStringLiteral("width and height must be 1..1000 cells"));
        QJsonArray lost;
        for (WorldCell *cell : world->cells()) {
            if ((cell->x() >= width || cell->y() >= height) && !cell->isEmpty())
                lost.append(cellPos(cell));
        }
        QJsonObject r;
        r.insert(L("width"), width);
        r.insert(L("height"), height);
        r.insert(L("cellsWithContentRemoved"), lost);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Resize %1x%2 -> %3x%4").arg(world->width()).arg(world->height()).arg(width).arg(height), r);
        if (QSize(width, height) != world->size())
            doc->resizeWorld(QSize(width, height));
        return r;
    });

    s->addMethod(L("world.info"), L("Active world: size, grid format, Generate Lots settings, counts, object types/groups."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        return worldInfo(requireWorld());
    });

    // ---- cells
    s->addMethod(L("cell.setMap"), L("Assign a .tmx to a cell (empty path clears it)."), true,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"path", T("string", "Absolute .tmx path, or empty to clear")}}),
                              req({"x", "y", "path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        WorldCell *cell = requireCell(doc->world(), QPoint(intParam(p, "x"), intParam(p, "y")));
        QString path;
        if (!stringParam(p, "path").trimmed().isEmpty())
            path = mapPathParam(p, "path", false);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Cell %1,%2 map = %3").arg(cell->x()).arg(cell->y()).arg(nativePath(path)));
        if (cell->mapFilePath() != path)
            doc->setCellMapName(cell, path);
        followCell(doc, cell);
        return cellJson(cell, false);
    });

    s->addMethod(L("cell.info"), L("One cell: map, lots, objects, properties."), false,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}}), req({"x", "y"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        return cellJson(requireCell(doc->world(), QPoint(intParam(p, "x"), intParam(p, "y"))), true);
    });

    s->addMethod(L("cell.list"), L("Cells of the world (default only those with a map, lots or objects)."), false,
                 schemaObject(props({{"all", T("boolean", "Include empty cells")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const bool all = boolParam(p, "all", false);
        QJsonArray list;
        for (WorldCell *cell : doc->world()->cells()) {
            if (all || !cell->isEmpty())
                list.append(cellJson(cell, false));
        }
        QJsonObject r;
        r.insert(L("cells"), list);
        return r;
    });

    s->addMethod(L("cell.edit"), L("Open a cell for editing (its own tab)."), false,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}}), req({"x", "y"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        WorldCell *cell = requireCell(doc->world(), QPoint(intParam(p, "x"), intParam(p, "y")));
        QList<ClosedDialog> closed;
        runWithoutDialogs([&]() { doc->editCell(cell); }, &closed);
        QJsonObject r = cellJson(cell, false);
        if (!closed.isEmpty())
            r.insert(L("dialogs"), closedJson(closed));
        return r;
    });

    s->addMethod(L("view.center"), L("Center the world view on a cell (or a cell view on a tile)."), false,
                 schemaObject(props({{"x", T("integer")}, {"y", T("integer")}, {"level", T("integer")}}), req({"x", "y"})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        captureView(p);
        return ok();
    });

    s->addMethod(L("view.follow"), L("Camera follows each edit (default on). Returns the current setting."), false,
                 schemaObject(props({{"enabled", T("boolean")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        if (p.contains(L("enabled")))
            gFollowEdits = boolParam(p, "enabled", true);
        QJsonObject r;
        r.insert(L("enabled"), gFollowEdits);
        return r;
    });

    s->addMethod(L("view.level"), L("Show a level in the active cell view (cell.edit opens one)."), false,
                 schemaObject(props({{"level", T("integer", "-32..31")}}), req({"level"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        Document *doc = docs()->currentDocument();
        if (!doc)
            throw Error(NoDocument, QStringLiteral("No document is open in WorldEd"));
        CellDocument *cellDoc = doc->asCellDocument();
        if (!cellDoc)
            throw Error(NoDocument, QStringLiteral("The active document is a world; open a cell with cell.edit first"));
        const int level = intParam(p, "level");
        if (level < MIN_WORLD_LEVEL || level > MAX_WORLD_LEVEL)
            throw Error(OutOfBounds, QStringLiteral("level must be between %1 and %2").arg(MIN_WORLD_LEVEL).arg(MAX_WORLD_LEVEL));
        if (!ctx.dryRun && cellDoc->currentLevel() != level)
            cellDoc->setCurrentLevel(level);
        QJsonObject r = ctx.dryRun ? dryRunResult(QStringLiteral("Show level %1").arg(level)) : ok();
        r.insert(L("level"), level);
        r.insert(L("cell"), cellPos(cellDoc->cell()));
        return r;
    });

    s->addMethod(L("view.zoom"), L("Set the zoom scale of the active view, world or cell (1 = 100%)."), false,
                 schemaObject(props({{"scale", T("number")}}), req({"scale"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        Document *doc = docs()->currentDocument();
        if (!doc || !doc->view())
            throw Error(NoDocument, QStringLiteral("No document view is open in WorldEd"));
        const double scale = p.value(L("scale")).toDouble(0);
        if (scale <= 0)
            throw Error(InvalidParams, QStringLiteral("scale must be > 0"));
        Zoomable *zoomable = doc->view()->zoomable();
        if (!zoomable)
            throw Error(InternalError, QStringLiteral("The active view cannot zoom"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Zoom to %1").arg(scale));
        zoomable->setScale(scale);
        QJsonObject r = ok();
        r.insert(L("scale"), zoomable->scale());
        r.insert(L("kind"), doc->asCellDocument() ? L("cell") : L("world"));
        return r;
    });

    // ---- lots
    s->addMethod(L("lot.place"), L("Place a .tbx/.tmx as a lot in a cell at local square x,y and level."), true,
                 schemaObject(props({{"cell", T("array", "[x,y] cell")}, {"path", T("string", "Absolute .tbx or .tmx")},
                                     {"x", T("integer", "Square in the cell")}, {"y", T("integer")}, {"level", T("integer")}}),
                              req({"cell", "path", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        WorldCell *cell = requireCell(world, cellParam(p));
        const QString path = mapPathParam(p, "path", true);
        const int x = intParam(p, "x"), y = intParam(p, "y"), level = levelParam(p, 0);
        if (x < 0 || y < 0 || x >= world->cellSize() || y >= world->cellSize())
            throw Error(OutOfBounds, QStringLiteral("x,y must be inside the cell (0..%1)").arg(world->cellSize() - 1));
        MapInfo *info = MapManager::instance()->mapInfo(path);
        if (!info || !info->isValid())
            throw Error(InvalidParams, QStringLiteral("Could not read map size of %1: %2")
                        .arg(nativePath(path), MapManager::instance()->errorString()));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Lot %1 (%2x%3) at %4,%5 level %6 in cell %7,%8")
                                .arg(QFileInfo(path).fileName()).arg(info->width()).arg(info->height())
                                .arg(x).arg(y).arg(level).arg(cell->x()).arg(cell->y()));
        WorldCellLot *lot = new WorldCellLot(cell, path, x, y, level, info->width(), info->height());
        const int index = cell->lots().size();
        doc->addCellLot(cell, index, lot);
        followCell(doc, cell);
        return lotJson(lot, index);
    });

    s->addMethod(L("lot.move"), L("Move a lot inside its cell, change its level, or move it to another cell (toCell)."), true,
                 schemaObject(props({{"cell", T("array")}, {"index", T("integer")}, {"x", T("integer")}, {"y", T("integer")},
                                     {"level", T("integer")}, {"toCell", T("array", "[x,y] destination cell")}}),
                              req({"cell", "index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        WorldCell *cell = requireCell(world, cellParam(p));
        const int index = intParam(p, "index");
        WorldCellLot *lot = requireLot(cell, index);
        const int x = intParam(p, "x", lot->x()), y = intParam(p, "y", lot->y());
        const int level = levelParam(p, lot->level());
        if (x < 0 || y < 0 || x >= world->cellSize() || y >= world->cellSize())
            throw Error(OutOfBounds, QStringLiteral("x,y must be inside the cell (0..%1)").arg(world->cellSize() - 1));
        WorldCell *target = p.contains(L("toCell")) ? requireCell(world, cellParam(p, "toCell")) : cell;
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Lot #%1 -> cell %2,%3 at %4,%5 level %6")
                                .arg(index).arg(target->x()).arg(target->y()).arg(x).arg(y).arg(level));
        if (target != cell) {
            WorldCellLot *moved = new WorldCellLot(target, lot->mapName(), x, y, level, lot->width(), lot->height());
            doc->removeCellLot(cell, index);
            const int newIndex = target->lots().size();
            doc->addCellLot(target, newIndex, moved);
            followCell(doc, target);
            return lotJson(moved, newIndex);
        }
        if (lot->pos() != QPoint(x, y))
            doc->moveCellLot(lot, QPoint(x, y));
        if (lot->level() != level)
            doc->setLotLevel(lot, level);
        followCell(doc, cell);
        return lotJson(lot, index);
    });

    s->addMethod(L("lot.remove"), L("Remove a lot from a cell."), true,
                 schemaObject(props({{"cell", T("array")}, {"index", T("integer")}}), req({"cell", "index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        WorldCell *cell = requireCell(doc->world(), cellParam(p));
        const int index = intParam(p, "index");
        const QJsonObject removed = lotJson(requireLot(cell, index), index);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Remove lot #%1 of cell %2,%3").arg(index).arg(cell->x()).arg(cell->y()), removed);
        doc->removeCellLot(cell, index);
        QJsonObject r;
        r.insert(L("removed"), removed);
        return r;
    });

    s->addMethod(L("lot.list"), L("Lots of one cell, or of the whole world."), false,
                 schemaObject(props({{"cell", T("array")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        QList<WorldCell*> cells;
        if (p.contains(L("cell")))
            cells << requireCell(doc->world(), cellParam(p));
        else
            cells = QList<WorldCell*>(doc->world()->cells().begin(), doc->world()->cells().end());
        QJsonArray list;
        for (WorldCell *cell : cells) {
            for (int i = 0; i < cell->lots().size(); ++i)
                list.append(lotJson(cell->lots().at(i), i));
        }
        QJsonObject r;
        r.insert(L("lots"), list);
        return r;
    });

    // ---- roads
    QJsonObject roadProps = props({{"x1", T("integer", "World square")}, {"y1", T("integer")},
                                   {"x2", T("integer")}, {"y2", T("integer")},
                                   {"width", T("integer")}, {"tile", T("string", "Road tile, e.g. blends_street_01_96")},
                                   {"lines", T("string", "Traffic lines name from Roads.txt")}});
    s->addMethod(L("road.add"), L("Add a straight road in world square coordinates (x1==x2 or y1==y2)."), true,
                 schemaObject(roadProps, req({"x1", "y1", "x2", "y2"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        const QPoint a(intParam(p, "x1"), intParam(p, "y1")), b(intParam(p, "x2"), intParam(p, "y2"));
        const int width = intParam(p, "width", 6);
        checkRoad(world, a, b, width);
        const QString tile = stringParam(p, "tile", QString());
        checkRoadTile(tile);
        TrafficLines *lines = linesParam(stringParam(p, "lines", QString()));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Road %1,%2 -> %3,%4 width %5").arg(a.x()).arg(a.y()).arg(b.x()).arg(b.y()).arg(width));
        Road *road = new Road(world, a.x(), a.y(), b.x(), b.y(), width, -1);
        road->setTileName(tile);
        road->setTrafficLines(lines);
        const int index = world->roads().size();
        doc->insertRoad(index, road);
        return roadJson(road, index);
    });

    QJsonObject roadEditProps = roadProps;
    roadEditProps.insert(L("index"), T("integer"));
    s->addMethod(L("road.edit"), L("Change a road's ends, width, tile or traffic lines."), true,
                 schemaObject(roadEditProps, req({"index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        const int index = intParam(p, "index");
        Road *road = requireRoad(world, index);
        const QPoint a(intParam(p, "x1", road->x1()), intParam(p, "y1", road->y1()));
        const QPoint b(intParam(p, "x2", road->x2()), intParam(p, "y2", road->y2()));
        const int width = intParam(p, "width", road->width());
        checkRoad(world, a, b, width);
        const QString tile = stringParam(p, "tile", road->tileName());
        checkRoadTile(tile);
        TrafficLines *lines = p.contains(L("lines")) ? linesParam(stringParam(p, "lines")) : road->trafficLines();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Road #%1 -> %2,%3 -> %4,%5 width %6").arg(index).arg(a.x()).arg(a.y()).arg(b.x()).arg(b.y()).arg(width));
        if (a != road->start() || b != road->end())
            doc->changeRoadCoords(road, a, b);
        if (width != road->width())
            doc->changeRoadWidth(road, width);
        if (tile != road->tileName())
            doc->changeRoadTileName(road, tile);
        if (lines != road->trafficLines())
            doc->changeRoadLines(road, lines);
        return roadJson(road, index);
    });

    s->addMethod(L("road.remove"), L("Remove a road."), true,
                 schemaObject(props({{"index", T("integer")}}), req({"index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const int index = intParam(p, "index");
        const QJsonObject removed = roadJson(requireRoad(doc->world(), index), index);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Remove road #%1").arg(index), removed);
        doc->removeRoad(index);
        QJsonObject r;
        r.insert(L("removed"), removed);
        return r;
    });

    s->addMethod(L("road.list"), L("Roads of the world, plus the road tiles and traffic lines from Roads.txt."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        QJsonArray list;
        for (int i = 0; i < doc->world()->roads().size(); ++i)
            list.append(roadJson(doc->world()->roads().at(i), i));
        QJsonArray tiles;
        for (const QString &t : RoadTemplates::instance()->roadTiles())
            tiles.append(t);
        QJsonArray lines;
        for (TrafficLines *l : RoadTemplates::instance()->trafficLines())
            lines.append(l->name);
        QJsonObject r;
        r.insert(L("roads"), list);
        r.insert(L("roadTiles"), tiles);
        r.insert(L("trafficLines"), lines);
        return r;
    });

    // ---- zones (world objects)
    QJsonObject zoneProps = props({{"cell", T("array", "[x,y] cell")},
                                   {"type", T("string", "Object type, e.g. TownZone, Forest, Nav, Vegitation")},
                                   {"group", T("string", "Object group (default: the type's group)")},
                                   {"name", T("string")},
                                   {"x", T("number", "Square in the cell")}, {"y", T("number")},
                                   {"w", T("number")}, {"h", T("number")},
                                   {"points", T("array", "[[x,y],...] for polygon/polyline")},
                                   {"geometry", T("string", "rect (default), polygon, polyline or point")},
                                   {"lineWidth", T("integer", "Polyline width")},
                                   {"level", T("integer")},
                                   {"properties", T("object", "{name: value}; missing definitions are added")},
                                   {"createType", T("boolean", "Add the object type if the world lacks it")}});
    s->addMethod(L("zone.add"), L("Add a world object (zone) to a cell: type/group, rect or points, level, properties."), true,
                 schemaObject(zoneProps, req({"cell", "type"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        WorldCell *cell = requireCell(world, cellParam(p));
        const QString typeName = stringParam(p, "type");
        ObjectType *ot = world->objectTypes().find(typeName);
        const bool createType = boolParam(p, "createType", false);
        if ((!ot || ot->isNull()) && !createType)
            requireObjectType(world, typeName);
        WorldObjectGroup *og = nullptr;
        if (p.contains(L("group")))
            og = requireObjectGroup(world, stringParam(p, "group"));
        const QString geometry = stringParam(p, "geometry", p.contains(L("points")) ? L("polygon") : L("rect"));
        const int level = levelParam(p, 0);
        WorldCellObjectPoints points;
        QRectF rect;
        ObjectGeometryType geomType = ObjectGeometryType::INVALID;
        if (geometry == QLatin1String("polygon") || geometry == QLatin1String("polyline")) {
            geomType = geometry == QLatin1String("polygon") ? ObjectGeometryType::Polygon : ObjectGeometryType::Polyline;
            points = pointsParam(p.value(L("points")), geomType == ObjectGeometryType::Polygon ? 3 : 2);
            checkCellPoints(world, points);
        } else if (geometry == QLatin1String("rect") || geometry == QLatin1String("point")) {
            rect = QRectF(p.value(L("x")).toDouble(), p.value(L("y")).toDouble(),
                          p.value(L("w")).toDouble(1), p.value(L("h")).toDouble(1));
            if (!p.value(L("x")).isDouble() || !p.value(L("y")).isDouble())
                throw Error(InvalidParams, QStringLiteral("x and y are required for a %1").arg(geometry));
            if (geometry == QLatin1String("point")) {
                geomType = ObjectGeometryType::Point;
                rect.setSize(QSizeF(1, 1));
                points += WorldCellObjectPoint(int(rect.x()), int(rect.y()));
            }
            checkCellRect(world, rect);
        } else {
            throw Error(InvalidParams, QStringLiteral("geometry must be rect, polygon, polyline or point"));
        }
        const QJsonObject properties = p.value(L("properties")).toObject();
        if (ctx.dryRun) {
            QStringList newDefs;
            for (auto it = properties.begin(); it != properties.end(); ++it) {
                if (!world->propertyDefinition(it.key()))
                    newDefs << it.key();
            }
            QJsonObject extra;
            extra.insert(L("newPropertyDefinitions"), QJsonArray::fromStringList(newDefs));
            extra.insert(L("createsType"), !ot || ot->isNull());
            return dryRunResult(QStringLiteral("Add %1 %2 in cell %3,%4 level %5").arg(geometry, typeName).arg(cell->x()).arg(cell->y()).arg(level), extra);
        }
        if (!ot || ot->isNull()) {
            doc->addObjectType(new ObjectType(typeName));
            ot = world->objectTypes().find(typeName);
        }
        if (!og)
            og = defaultGroupForType(world, ot);
        // Definitions first (their own undo entries inside this call's step).
        QHash<QString, PropertyDef*> defs;
        for (auto it = properties.begin(); it != properties.end(); ++it)
            defs.insert(it.key(), ensurePropertyDef(doc, it.key(), false));
        const QString name = stringParam(p, "name", QString());
        WorldCellObject *obj = new WorldCellObject(cell, name.isEmpty() ? ot->name() : name, ot, og,
                                                   geomType == ObjectGeometryType::INVALID || geomType == ObjectGeometryType::Point ? rect.x() : points.first().x,
                                                   geomType == ObjectGeometryType::INVALID || geomType == ObjectGeometryType::Point ? rect.y() : points.first().y,
                                                   level,
                                                   rect.isValid() ? rect.width() : 1, rect.isValid() ? rect.height() : 1);
        if (geomType != ObjectGeometryType::INVALID) {
            obj->setGeometryType(geomType);
            obj->setPoints(points);
            if (geomType != ObjectGeometryType::Point)
                obj->calculateBounds();
            if (geomType == ObjectGeometryType::Polyline)
                obj->setPolylineWidth(qMax(1, intParam(p, "lineWidth", 1)));
        }
        if (obj->isBasement()) {
            if (PropertyTemplate *pt = world->propertyTemplate(QStringLiteral("Basement"))) {
                obj->addTemplate(obj->templates().size(), pt);
                for (Property *property : pt->properties()) {
                    if (PropertyDef *pd = world->propertyDefinition(property->mDefinition->mName))
                        obj->addProperty(obj->properties().size(), new Property(pd, pd->mDefaultValue));
                }
            }
        }
        WorldObjectValidation::applyCreationDefaults(obj);
        for (auto it = properties.begin(); it != properties.end(); ++it) {
            PropertyDef *pd = defs.value(it.key());
            const QString value = it.value().isString() ? it.value().toString() : it.value().toVariant().toString();
            if (Property *existing = obj->properties().find(pd))
                existing->mValue = value;
            else
                obj->addProperty(obj->properties().size(), new Property(pd, value));
        }
        const int index = cell->objects().size();
        doc->addCellObject(cell, index, obj);
        followCell(doc, cell);
        return objectJson(obj, index);
    });

    QJsonObject zoneEditProps = zoneProps;
    zoneEditProps.insert(L("index"), T("integer"));
    zoneEditProps.insert(L("properties"), T("object", "{name: value}; null removes the property"));
    s->addMethod(L("zone.edit"), L("Change a world object: type, group, name, rect or points, level, properties."), true,
                 schemaObject(zoneEditProps, req({"cell", "index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        WorldCell *cell = requireCell(world, cellParam(p));
        const int index = intParam(p, "index");
        WorldCellObject *obj = requireObject(cell, index);
        ObjectType *ot = p.contains(L("type")) ? requireObjectType(world, stringParam(p, "type")) : nullptr;
        WorldObjectGroup *og = p.contains(L("group")) ? requireObjectGroup(world, stringParam(p, "group")) : nullptr;
        const int level = levelParam(p, obj->level());
        QRectF rect = obj->bounds();
        const bool hasRect = p.contains(L("x")) || p.contains(L("y")) || p.contains(L("w")) || p.contains(L("h"));
        if (hasRect) {
            if (!obj->isRectangle())
                throw Error(InvalidParams, QStringLiteral("Object #%1 is a %2: change it with points").arg(index).arg(geometryName(obj)));
            rect = QRectF(p.value(L("x")).toDouble(rect.x()), p.value(L("y")).toDouble(rect.y()),
                          p.value(L("w")).toDouble(rect.width()), p.value(L("h")).toDouble(rect.height()));
            checkCellRect(world, rect);
        }
        WorldCellObjectPoints points;
        if (p.contains(L("points"))) {
            if (obj->isRectangle())
                throw Error(InvalidParams, QStringLiteral("Object #%1 is a rect: change it with x,y,w,h").arg(index));
            points = pointsParam(p.value(L("points")), obj->isPolygon() ? 3 : (obj->isPolyline() ? 2 : 1));
            checkCellPoints(world, points);
        }
        const QJsonObject properties = p.value(L("properties")).toObject();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Edit object #%1 of cell %2,%3").arg(index).arg(cell->x()).arg(cell->y()), objectJson(obj, index));
        if (ot && ot != obj->type())
            doc->setCellObjectType(obj, ot->name());
        if (og && og != obj->group())
            doc->setCellObjectGroup(obj, og);
        if (p.contains(L("name")) && stringParam(p, "name") != obj->name())
            doc->setCellObjectName(obj, stringParam(p, "name"));
        if (level != obj->level())
            doc->setObjectLevel(obj, level);
        if (hasRect) {
            if (rect.topLeft() != obj->pos())
                doc->moveCellObject(obj, rect.topLeft());
            if (rect.size() != obj->size())
                doc->resizeCellObject(obj, rect.size());
        }
        if (!points.isEmpty() && points != obj->points())
            doc->setCellObjectPoints(cell, index, points);
        if (p.contains(L("lineWidth")) && obj->isPolyline())
            doc->setCellObjectPolylineWidth(cell, index, qMax(1, intParam(p, "lineWidth")));
        for (auto it = properties.begin(); it != properties.end(); ++it) {
            PropertyDef *pd = world->propertyDefinition(it.key());
            Property *existing = pd ? obj->properties().find(pd) : nullptr;
            if (it.value().isNull()) {
                if (existing)
                    doc->removeProperty(obj, obj->properties().indexOf(existing));
                continue;
            }
            const QString value = it.value().isString() ? it.value().toString() : it.value().toVariant().toString();
            if (existing) {
                if (existing->mValue != value)
                    doc->setPropertyValue(obj, existing, value);
            } else {
                ensurePropertyDef(doc, it.key(), false);
                doc->addProperty(obj, it.key(), value);
            }
        }
        followCell(doc, cell);
        return objectJson(obj, index);
    });

    s->addMethod(L("zone.remove"), L("Remove world objects from a cell (index or indices)."), true,
                 schemaObject(props({{"cell", T("array")}, {"index", T("integer")}, {"indices", T("array")}}), req({"cell"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        WorldCell *cell = requireCell(doc->world(), cellParam(p));
        QList<int> indices;
        if (p.contains(L("index")))
            indices << intParam(p, "index");
        for (const QJsonValue &v : p.value(L("indices")).toArray())
            indices << v.toInt(-1);
        if (indices.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Pass index or indices"));
        std::sort(indices.begin(), indices.end());
        indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
        QJsonArray removed;
        for (int i : indices)
            removed.append(objectJson(requireObject(cell, i), i));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Remove %1 object(s) of cell %2,%3").arg(indices.size()).arg(cell->x()).arg(cell->y()),
                                QJsonObject{{L("removed"), removed}});
        for (int k = indices.size() - 1; k >= 0; --k)
            doc->removeCellObject(cell, indices.at(k));
        QJsonObject r;
        r.insert(L("removed"), removed);
        return r;
    });

    s->addMethod(L("zone.list"), L("World objects of one cell or all cells, filtered by type, group or level."), false,
                 schemaObject(props({{"cell", T("array")}, {"type", T("string")}, {"group", T("string")}, {"level", T("integer")}})),
                 [](const QJsonObject &p, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        QList<WorldCell*> cells;
        if (p.contains(L("cell")))
            cells << requireCell(doc->world(), cellParam(p));
        else
            cells = QList<WorldCell*>(doc->world()->cells().begin(), doc->world()->cells().end());
        const QString type = stringParam(p, "type", QString());
        const QString group = stringParam(p, "group", QString());
        const bool byLevel = p.contains(L("level"));
        const int level = intParam(p, "level", 0);
        QJsonArray list;
        for (WorldCell *cell : cells) {
            for (int i = 0; i < cell->objects().size(); ++i) {
                WorldCellObject *obj = cell->objects().at(i);
                if (!type.isEmpty() && (!obj->type() || obj->type()->name() != type))
                    continue;
                if (!group.isEmpty() && (!obj->group() || obj->group()->name() != group))
                    continue;
                if (byLevel && obj->level() != level)
                    continue;
                list.append(objectJson(obj, i));
            }
        }
        QJsonObject r;
        r.insert(L("objects"), list);
        return r;
    });

    s->addMethod(L("spawn.add"), L("Add a player spawn point (SpawnPoint object, 1x1) with professions."), true,
                 schemaObject(props({{"cell", T("array")}, {"x", T("integer")}, {"y", T("integer")}, {"level", T("integer")},
                                     {"professions", T("array", "Profession ids, default unemployed")}}),
                              req({"cell", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        WorldCell *cell = requireCell(world, cellParam(p));
        const int x = intParam(p, "x"), y = intParam(p, "y"), level = levelParam(p, 0);
        checkCellRect(world, QRectF(x, y, 1, 1));
        QStringList professions = stringListParam(p, "professions");
        if (professions.isEmpty())
            professions << L("unemployed");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Spawn point at %1,%2 level %3 in cell %4,%5 (%6)")
                                .arg(x).arg(y).arg(level).arg(cell->x()).arg(cell->y()).arg(professions.join(L(","))));
        ObjectType *type = world->objectType(L("SpawnPoint"));
        if (!type) {
            doc->addObjectType(new ObjectType(L("SpawnPoint")));
            type = world->objectType(L("SpawnPoint"));
        }
        PropertyDef *pd = world->propertyDefinition(L("Professions"));
        if (!pd) {
            PropertyEnum *pe = world->propertyEnums().find(L("Professions"));
            doc->addPropertyDefinition(new PropertyDef(L("Professions"), L("unemployed"),
                                                       QStringLiteral("Comma-separated list of professions that may spawn here."), pe));
            pd = world->propertyDefinition(L("Professions"));
        }
        if (!world->propertyTemplate(L("SpawnPoint"))) {
            PropertyTemplate *pt = new PropertyTemplate;
            pt->mName = L("SpawnPoint");
            pt->mDescription = QStringLiteral("This template holds the default set of properties for all spawn points in the world.");
            pt->addProperty(0, new Property(pd, pd->mDefaultValue));
            doc->addTemplate(pt);
        }
        WorldObjectGroup *og = world->objectGroups().find(L("SpawnPoint"));
        if (!og)
            og = defaultGroupForType(world, type);
        WorldCellObject *obj = new WorldCellObject(cell, QString(), type, og, x, y, level, 1, 1);
        WorldObjectValidation::applyCreationDefaults(obj);
        const QString value = professions.join(L(","));
        if (Property *prop = obj->properties().find(pd))
            prop->mValue = value;
        else
            obj->addProperty(obj->properties().size(), new Property(pd, value));
        const int index = cell->objects().size();
        doc->addCellObject(cell, index, obj);
        followCell(doc, cell);
        return objectJson(obj, index);
    });

    // ---- street names
    auto streetsDock = []() -> StreetNamesDock* {
        StreetNamesDock *dock = gWindow ? gWindow->findChild<StreetNamesDock*>() : nullptr;
        if (!dock)
            throw Error(InternalError, QStringLiteral("Street Names dock not found"));
        return dock;
    };
    auto streetJson = [](const StreetNameRecord &street, int index) {
        QJsonObject o;
        o.insert(L("index"), index);
        o.insert(L("name"), street.name);
        o.insert(L("width"), street.width);
        QJsonArray pts;
        for (const QPointF &pt : street.points)
            pts.append(QJsonArray{pt.x(), pt.y()});
        o.insert(L("points"), pts);
        return o;
    };
    s->addMethod(L("street.name"), L("Street names (streets.xml, saved with world.save): add a named polyline, "
                                     "rename/reshape one (index or oldName), or remove it."), true,
                 schemaObject(props({{"name", T("string")}, {"points", T("array", "[[x,y],...] game world squares (with world origin)")},
                                     {"width", T("integer")}, {"index", T("integer")}, {"oldName", T("string")},
                                     {"remove", T("boolean")}})),
                 [streetsDock, streetJson](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        StreetNamesDock *dock = streetsDock();
        QVector<StreetNameRecord> streets = dock->streets();
        int index = intParam(p, "index", -1);
        const QString oldName = stringParam(p, "oldName", QString());
        if (index < 0 && !oldName.isEmpty()) {
            for (int i = 0; i < streets.size(); ++i) {
                if (streets.at(i).name == oldName) {
                    index = i;
                    break;
                }
            }
            if (index < 0)
                throw Error(NotFound, QStringLiteral("No street named '%1'").arg(oldName));
        }
        if (index >= streets.size())
            throw Error(NotFound, QStringLiteral("No street #%1 (there are %2)").arg(index).arg(streets.size()));
        QPolygonF points;
        if (p.contains(L("points"))) {
            for (const QJsonValue &v : p.value(L("points")).toArray()) {
                const QJsonArray a = v.toArray();
                if (a.size() != 2)
                    throw Error(InvalidParams, QStringLiteral("Each point must be [x,y]"));
                const QPointF pt(a.at(0).toDouble(), a.at(1).toDouble());
                if (!points.isEmpty() && points.last() == pt)
                    continue;
                points << pt;
            }
            if (points.size() < 2)
                throw Error(InvalidParams, QStringLiteral("A street needs at least two distinct points"));
        }
        QString what;
        int selected = index;
        if (boolParam(p, "remove", false)) {
            if (index < 0)
                throw Error(InvalidParams, QStringLiteral("Pass index or oldName to remove"));
            what = QStringLiteral("Remove street '%1'").arg(streets.at(index).name);
            streets.remove(index);
            selected = -1;
        } else if (index < 0) {
            const QString name = stringParam(p, "name").trimmed();
            if (name.isEmpty())
                throw Error(InvalidParams, QStringLiteral("name must not be empty"));
            if (points.isEmpty())
                throw Error(InvalidParams, QStringLiteral("A new street needs points (or pass index/oldName to rename)"));
            StreetNameRecord street;
            street.name = name;
            street.width = qMax(1, intParam(p, "width", 5));
            street.points = points;
            streets.append(street);
            selected = streets.size() - 1;
            what = QStringLiteral("Add street '%1'").arg(name);
        } else {
            StreetNameRecord &street = streets[index];
            if (p.contains(L("name"))) {
                const QString name = stringParam(p, "name").trimmed();
                if (name.isEmpty())
                    throw Error(InvalidParams, QStringLiteral("name must not be empty"));
                street.name = name;
            }
            if (p.contains(L("width")))
                street.width = qMax(1, intParam(p, "width"));
            if (!points.isEmpty())
                street.points = points;
            what = QStringLiteral("Edit street '%1'").arg(street.name);
        }
        if (ctx.dryRun)
            return dryRunResult(what);
        if (streets != dock->streets())
            doc->undoStack()->push(new StreetNamesCommand(dock, dock->streets(), streets, selected, ctx.label));
        QJsonObject r;
        r.insert(L("did"), what);
        r.insert(L("count"), streets.size());
        if (selected >= 0)
            r.insert(L("street"), streetJson(streets.at(selected), selected));
        return r;
    });

    s->addMethod(L("street.list"), L("Street names of the active world."), false, QJsonObject(),
                 [streetsDock, streetJson](const QJsonObject &, Context &) -> QJsonValue {
        requireWorld();
        StreetNamesDock *dock = streetsDock();
        QJsonArray list;
        for (int i = 0; i < dock->streets().size(); ++i)
            list.append(streetJson(dock->streets().at(i), i));
        QJsonObject r;
        r.insert(L("streets"), list);
        return r;
    });

    // ---- BMP
    s->addMethod(L("bmp.list"), L("World BMP images (BMP To TMX sources): file, cells covered, vegetation image."), false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        QJsonArray list;
        for (int i = 0; i < doc->world()->bmps().size(); ++i) {
            WorldBMP *bmp = doc->world()->bmps().at(i);
            QJsonObject o;
            o.insert(L("index"), i);
            o.insert(L("path"), nativePath(bmp->filePath()));
            o.insert(L("vegetation"), nativePath(vegetationPath(bmp->filePath())));
            o.insert(L("x"), bmp->x());
            o.insert(L("y"), bmp->y());
            o.insert(L("w"), bmp->width());
            o.insert(L("h"), bmp->height());
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("bmps"), list);
        r.insert(L("rulesFile"), nativePath(rulesFilePath(doc->world())));
        return r;
    });

    s->addMethod(L("bmp.paint"), L("Paint pixels of the world BMP covering a cell (rect and/or points, cell squares) "
                                   "with a color or a Rules.txt type (label, alias or tile). Undoable."), true,
                 schemaObject(props({{"cell", T("array")}, {"x", T("integer")}, {"y", T("integer")}, {"w", T("integer")}, {"h", T("integer")},
                                     {"points", T("array", "[[x,y],...]")}, {"color", T("string", "#rrggbb")},
                                     {"type", T("string", "Rules.txt label, alias or tile name")},
                                     {"layer", T("string", "ground (default) or vegetation; with type it comes from the rule")}}),
                              req({"cell"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        WorldCell *cell = requireCell(world, cellParam(p));
        WorldBMP *bmp = bmpForCell(world, cell);
        if (!bmp)
            throw Error(NotFound, QStringLiteral("No world BMP covers cell %1,%2 (see bmp.list)").arg(cell->x()).arg(cell->y()));
        QRgb color = 0;
        int bitmap = 0;
        QString label;
        if (p.contains(L("type"))) {
            const BmpRuleInfo rule = findBmpRule(world, stringParam(p, "type"));
            color = rule.color;
            bitmap = rule.bitmap;
            label = rule.label;
        } else if (p.contains(L("color"))) {
            color = colorParam(p, "color").rgb();
            const QString layer = stringParam(p, "layer", L("ground"));
            if (layer == QLatin1String("vegetation") || layer == QLatin1String("veg"))
                bitmap = 1;
            else if (layer != QLatin1String("ground"))
                throw Error(InvalidParams, QStringLiteral("layer must be ground or vegetation"));
        } else {
            throw Error(InvalidParams, QStringLiteral("Pass color or type"));
        }
        const int cs = world->cellSize();
        QVector<QPoint> squares;
        if (p.contains(L("x")) || p.contains(L("w"))) {
            const QRect r(intParam(p, "x"), intParam(p, "y"), intParam(p, "w", 1), intParam(p, "h", 1));
            checkCellRect(world, r);
            for (int y = r.top(); y <= r.bottom(); ++y)
                for (int x = r.left(); x <= r.right(); ++x)
                    squares << QPoint(x, y);
        }
        for (const QJsonValue &v : p.value(L("points")).toArray()) {
            const QPoint q = pointValue(v, QStringLiteral("Each point"));
            if (q.x() < 0 || q.y() < 0 || q.x() >= cs || q.y() >= cs)
                throw Error(OutOfBounds, QStringLiteral("Point %1,%2 is outside the cell").arg(q.x()).arg(q.y()));
            squares << q;
        }
        if (squares.isEmpty())
            throw Error(InvalidParams, QStringLiteral("Pass x,y,w,h and/or points"));
        const QString path = bitmap == 1 ? vegetationPath(bmp->filePath()) : bmp->filePath();
        if (!QFileInfo::exists(path))
            throw Error(NotFound, QStringLiteral("Image not found: %1").arg(nativePath(path)));
        QJsonObject r;
        r.insert(L("file"), nativePath(path));
        r.insert(L("color"), QColor(color).name());
        r.insert(L("layer"), bitmap == 1 ? L("vegetation") : L("ground"));
        if (!label.isEmpty())
            r.insert(L("rule"), label);
        r.insert(L("pixels"), squares.size());
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Paint %1 pixel(s) of %2").arg(squares.size()).arg(nativePath(path)), r);
        QFile in(path);
        if (!in.open(QIODevice::ReadOnly))
            throw Error(InternalError, QStringLiteral("Could not read %1").arg(nativePath(path)));
        FileVersion version;
        version.path = path;
        version.existed = true;
        version.before = in.readAll();
        in.close();
        QImage image;
        if (!image.loadFromData(version.before))
            throw Error(InternalError, QStringLiteral("Could not decode %1").arg(nativePath(path)));
        const QImage::Format format = image.format();
        QImage canvas = image.convertToFormat(QImage::Format_ARGB32);
        const QPoint origin((cell->x() - bmp->x()) * cs, (cell->y() - bmp->y()) * cs);
        int changed = 0;
        for (const QPoint &q : squares) {
            const QPoint px = origin + q;
            if (!canvas.rect().contains(px))
                continue;
            if (canvas.pixel(px) != (color | 0xff000000u)) {
                canvas.setPixel(px, color | 0xff000000u);
                ++changed;
            }
        }
        r.insert(L("changed"), changed);
        if (changed == 0)
            return r;
        QBuffer buffer(&version.after);
        buffer.open(QIODevice::WriteOnly);
        if (!canvas.convertToFormat(format).save(&buffer, imageFormatForPath(path).constData()))
            throw Error(InternalError, QStringLiteral("Could not encode %1").arg(nativePath(path)));
        doc->undoStack()->push(new FileContentsCommand(ctx.label, QVector<FileVersion>() << version));
        followCell(doc, cell);
        return r;
    });

    // ---- Tiles From -> To
    s->addMethod(L("tiles.replace"), L("Tiles From -> To in the TMX of every cell (or the listed cells): from/to/layers, "
                                       "or a FromTo rulesFile. Rewrites the .tmx files; undo restores them."), true,
                 schemaObject(props({{"from", T("array", "Tile names to replace")}, {"to", T("array", "Replacement tiles (random pick)")},
                                     {"layers", T("array", "Layer names, default every tile layer")},
                                     {"rulesFile", T("string", "FromTo .txt file instead of from/to")},
                                     {"cells", T("array", "\"all\" (default) or [[x,y],...]")}, {"seed", T("integer")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        QList<FromToRule> rules;
        const QString rulesFile = optionalAbsolutePath(p, "rulesFile");
        if (!rulesFile.isEmpty()) {
            rules = readFromToFile(rulesFile);
        } else {
            FromToRule rule;
            rule.from = stringListParam(p, "from");
            rule.to = stringListParam(p, "to");
            rule.layers = stringListParam(p, "layers");
            if (rule.from.isEmpty() || rule.to.isEmpty())
                throw Error(InvalidParams, QStringLiteral("Pass from and to (or rulesFile)"));
            rules << rule;
        }
        for (const FromToRule &rule : rules) {
            for (const QString &t : rule.from + rule.to) {
                if (!BuildingEditor::BuildingTilesMgr::legalTileName(t))
                    throw Error(InvalidParams, QStringLiteral("Invalid tile name '%1'").arg(t));
            }
        }
        bool all = true;
        const QList<WorldCell*> chosen = cellsParam(world, p, "cells", &all);
        QStringList fileNames;
        for (WorldCell *cell : (all ? QList<WorldCell*>(world->cells().begin(), world->cells().end()) : chosen)) {
            const QString f = cell->mapFilePath();
            if (!f.isEmpty() && !fileNames.contains(f))
                fileNames << f;
        }
        if (fileNames.isEmpty())
            throw Error(InvalidParams, QStringLiteral("No cell in scope has a map"));
        QRandomGenerator random(quint32(intParam(p, "seed", 1)));
        QVector<FileVersion> versions;
        QJsonArray perFile;
        int total = 0;
        for (const QString &fileName : fileNames) {
            MapInfo *mapInfo = MapManager::instance()->loadMap(fileName);
            if (!mapInfo || !mapInfo->map())
                throw Error(NotFound, QStringLiteral("Could not load %1: %2").arg(nativePath(fileName), MapManager::instance()->errorString()));
            QScopedPointer<Tiled::Map> map(mapInfo->map()->clone());
            QHash<QString, Tiled::Tileset*> byName;
            for (Tiled::Tileset *ts : map->tilesets())
                byName.insert(ts->name(), ts);
            QHash<QPair<Tiled::TileLayer*, Tiled::Tile*>, QList<Tiled::Tile*>> mapping;
            QSet<Tiled::TileLayer*> layers;
            for (const FromToRule &rule : rules) {
                QList<Tiled::Tile*> fromTiles, toTiles;
                QString error;
                for (const QString &t : rule.from) {
                    Tiled::Tile *tile = resolveTile(map.data(), byName, t, &error);
                    if (!tile)
                        throw Error(NotFound, QStringLiteral("%1: %2").arg(QFileInfo(fileName).fileName(), error));
                    fromTiles << tile;
                }
                for (const QString &t : rule.to) {
                    Tiled::Tile *tile = resolveTile(map.data(), byName, t, &error);
                    if (!tile)
                        throw Error(NotFound, QStringLiteral("%1: %2").arg(QFileInfo(fileName).fileName(), error));
                    toTiles << tile;
                }
                for (Tiled::Layer *layer : map->layers()) {
                    Tiled::TileLayer *tl = layer->asTileLayer();
                    if (!tl)
                        continue;
                    if (!rule.layers.isEmpty() && !rule.layers.contains(tl->name()))
                        continue;
                    layers.insert(tl);
                    for (Tiled::Tile *tile : fromTiles)
                        mapping.insert(qMakePair(tl, tile), toTiles);
                }
            }
            int count = 0;
            for (Tiled::TileLayer *tl : layers) {
                for (int y = 0; y < tl->height(); ++y) {
                    for (int x = 0; x < tl->width(); ++x) {
                        const Tiled::Cell c = tl->cellAt(x, y);
                        if (!c.tile)
                            continue;
                        auto it = mapping.constFind(qMakePair(tl, c.tile));
                        if (it == mapping.constEnd())
                            continue;
                        const QList<Tiled::Tile*> &choices = it.value();
                        tl->setCell(x, y, Tiled::Cell(choices.at(int(random.bounded(quint32(choices.size()))))));
                        ++count;
                    }
                }
            }
            QJsonObject f;
            f.insert(L("file"), nativePath(fileName));
            f.insert(L("replaced"), count);
            perFile.append(f);
            total += count;
            if (count == 0 || ctx.dryRun)
                continue;
            FileVersion version;
            version.path = mapInfo->path();
            version.existed = true;
            QFile in(version.path);
            if (!in.open(QIODevice::ReadOnly))
                throw Error(InternalError, QStringLiteral("Could not read %1").arg(nativePath(version.path)));
            version.before = in.readAll();
            in.close();
            Tiled::MapWriter writer;
            writer.setLayerDataFormat(world->getBMPToTMXSettings().compress ? Tiled::MapWriter::Base64Zlib
                                                                           : Tiled::MapWriter::CSV);
            writer.setDtdEnabled(false);
            QBuffer buffer(&version.after);
            buffer.open(QIODevice::WriteOnly);
            writer.writeMap(map.data(), &buffer, QFileInfo(version.path).absolutePath());
            buffer.close();
            if (version.after.isEmpty())
                throw Error(InternalError, QStringLiteral("Could not write %1: %2").arg(nativePath(version.path), writer.errorString()));
            versions << version;
        }
        QJsonObject r;
        r.insert(L("replaced"), total);
        r.insert(L("files"), perFile);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Replace %1 tile(s) in %2 map(s)").arg(total).arg(fileNames.size()), r);
        if (!versions.isEmpty())
            doc->undoStack()->push(new FileContentsCommand(ctx.label, versions));
        return r;
    });

    // ---- lots / mod export
    QJsonObject lotsProps = props({{"cells", T("array", "\"all\" (default) or [[x,y],...]")},
                                   {"outDir", T("string", "Lots folder (default: the world's setting)")},
                                   {"zombieSpawnMap", T("string", "Zombie spawn map image")},
                                   {"createSpawnMap", T("boolean", "Write a blank (black) spawn map if the file is missing")},
                                   {"tileDefFolder", T("string", "Folder with newtiledefinitions.tiles (default: game folder)")},
                                   {"worldOrigin", T("array", "[x,y] game cell of world cell 0,0")},
                                   {"threads", T("integer")},
                                   {"fillHoles", T("string", "report (default), nearest or tile")},
                                   {"holeFillTile", T("string")},
                                   {"preservePlacedTrees", T("boolean")}, {"exportTextSources", T("boolean")},
                                   {"timeoutSec", T("integer", "Default 3600")}});
    s->addMethod(L("lots.generate"), L("Generate Lots (.lotheader/.lotpack/chunkdata) with no dialog. Settings changes are one undo step. "
                                       "Returns the files written, failures and summary."), true,
                 schemaObject(lotsProps),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        return generateLots(doc, p, QString(), ctx);
    });

    QJsonObject modProps = lotsProps;
    modProps.remove(L("outDir"));
    modProps.insert(L("modsRoot"), T("string", "Folder that receives the mod folder (e.g. Zomboid/mods)"));
    modProps.insert(L("modId"), T("string"));
    modProps.insert(L("modName"), T("string", "Default: modId"));
    modProps.insert(L("mapName"), T("string", "Map folder name under media/maps"));
    modProps.insert(L("poster"), T("string", "poster.png to copy"));
    modProps.insert(L("create42"), T("boolean", "Also write 42.0/ metadata (default true)"));
    modProps.insert(L("description"), T("string", "map.info description"));
    modProps.insert(L("lots"), T("array", "Extra map folders this map loads on top of, in map.info lots= lines (e.g. [\"Muldraugh, KY\"])"));
    modProps.insert(L("fixed2x"), T("boolean", "map.info fixed2x=true (default true)"));
    modProps.insert(L("overwriteInfo"), T("boolean", "Rewrite map.info and mod.info even if they exist (default false)"));
    modProps.insert(L("thumb"), T("string", "PNG copied to the map folder as thumb.png (map list picture)"));
    modProps.insert(L("spawnPyramidImage"), T("string", "PNG of the whole world (e.g. from world.createImage) turned into spawnSelectImagePyramid.zip"));
    modProps.insert(L("spawnPoints"), T("boolean", "Write spawnpoints.lua from the SpawnPoint objects (default true)"));
    modProps.insert(L("objects"), T("boolean", "Write objects.lua from the world objects/zones (default true)"));
    s->addMethod(L("mod.export"), L("Export Complete Mod (8x8): mod folder, mod.info, map.info, lots and fishing zones, no dialog."), true,
                 schemaObject(modProps, req({"modsRoot", "modId", "mapName"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const QString root = absolutePath(p, "modsRoot");
        const QString modId = stringParam(p, "modId").trimmed();
        const QString mapName = stringParam(p, "mapName").trimmed();
        const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_. -]+$"));
        if (!safe.match(modId).hasMatch() || !safe.match(mapName).hasMatch())
            throw Error(InvalidParams, QStringLiteral("modId and mapName must use letters, digits, space, _ . -"));
        const QString modName = stringParam(p, "modName", modId).trimmed();
        const QString poster = optionalAbsolutePath(p, "poster");
        if (!poster.isEmpty() && !QFileInfo::exists(poster))
            throw Error(NotFound, QStringLiteral("Poster not found: %1").arg(nativePath(poster)));
        const bool create42 = boolParam(p, "create42", true);
        const bool overwriteInfo = boolParam(p, "overwriteInfo", false);
        const QString thumb = optionalAbsolutePath(p, "thumb");
        if (!thumb.isEmpty() && !QFileInfo::exists(thumb))
            throw Error(NotFound, QStringLiteral("thumb not found: %1").arg(nativePath(thumb)));
        const QString pyramidImage = optionalAbsolutePath(p, "spawnPyramidImage");
        if (!pyramidImage.isEmpty() && !QFileInfo::exists(pyramidImage))
            throw Error(NotFound, QStringLiteral("spawnPyramidImage not found: %1").arg(nativePath(pyramidImage)));
        const QString modDir = QDir(root).filePath(modId);
        const QString mapDir = QDir(modDir).filePath(L("common/media/maps/") + mapName);
        if (ctx.dryRun) {
            QJsonObject r = generateLots(doc, p, mapDir, ctx);
            r.insert(L("modDir"), nativePath(modDir));
            return r;
        }
        if (!QDir().mkpath(mapDir))
            throw Error(InternalError, QStringLiteral("Could not create %1").arg(nativePath(mapDir)));
        if (create42 && !QDir().mkpath(QDir(modDir).filePath(L("42.0"))))
            throw Error(InternalError, QStringLiteral("Could not create the 42.0 folder"));
        QJsonObject r = generateLots(doc, p, mapDir, ctx);
        QStringList written;
        QString modInfo = QStringLiteral("name=%1\nid=%2\ndescription=Map exported by WorldEd\n").arg(modName, modId);
        if (!poster.isEmpty())
            modInfo += QStringLiteral("poster=poster.png\n");
        QStringList metaDirs;
        metaDirs << QDir(modDir).filePath(L("common"));
        if (create42)
            metaDirs << QDir(modDir).filePath(L("42.0"));
        for (const QString &dir : metaDirs) {
            QDir().mkpath(dir);
            if (!writeMetadataText(QDir(dir).filePath(L("mod.info")), modInfo, overwriteInfo, &written))
                throw Error(InternalError, QStringLiteral("Could not write mod.info in %1").arg(nativePath(dir)));
            const QString posterTarget = QDir(dir).filePath(L("poster.png"));
            if (!poster.isEmpty() && !QFileInfo::exists(posterTarget)) {
                if (!QFile::copy(poster, posterTarget))
                    throw Error(InternalError, QStringLiteral("Could not copy poster.png to %1").arg(nativePath(dir)));
                written << nativePath(posterTarget);
            }
        }
        QString mapInfo = QStringLiteral("title=%1\n").arg(mapName);
        for (const QJsonValue &lot : p.value(L("lots")).toArray()) {
            const QString name = lot.toString().trimmed();
            if (!name.isEmpty())
                mapInfo += QStringLiteral("lots=%1\n").arg(name);
        }
        const QString description = stringParam(p, "description", QString()).trimmed();
        if (!description.isEmpty())
            mapInfo += QStringLiteral("description=%1\n").arg(QString(description).replace(QLatin1Char('\n'), QLatin1Char(' ')));
        if (boolParam(p, "fixed2x", true))
            mapInfo += QStringLiteral("fixed2x=true\n");
        if (!writeMetadataText(QDir(mapDir).filePath(L("map.info")), mapInfo, overwriteInfo, &written))
            throw Error(InternalError, QStringLiteral("Could not write map.info"));
        QStringList luaWarnings;
        if (boolParam(p, "spawnPoints", true)) {
            if (countSpawnPoints(doc->world()) == 0) {
                luaWarnings << QStringLiteral("No SpawnPoint object: spawnpoints.lua not written (add one with spawn.add)");
            } else {
                const QString file = QDir(mapDir).filePath(L("spawnpoints.lua"));
                LuaWriter lw;
                if (!lw.writeSpawnPoints(doc->world(), file))
                    throw Error(InternalError, QStringLiteral("Could not write spawnpoints.lua: %1").arg(lw.errorString()));
                written << nativePath(file);
                luaWarnings += lw.warnings();
            }
        }
        if (boolParam(p, "objects", true)) {
            const QString file = QDir(mapDir).filePath(L("objects.lua"));
            LuaWriter lw;
            if (!lw.writeWorldObjects(doc->world(), file))
                throw Error(InternalError, QStringLiteral("Could not write objects.lua: %1").arg(lw.errorString()));
            written << nativePath(file);
            luaWarnings += lw.warnings();
        }
        if (!thumb.isEmpty()) {
            const QString target = QDir(mapDir).filePath(L("thumb.png"));
            QFile::remove(target);
            if (!QFile::copy(thumb, target))
                throw Error(InternalError, QStringLiteral("Could not copy thumb.png to %1").arg(nativePath(mapDir)));
            written << nativePath(target);
        }
        if (!pyramidImage.isEmpty()) {
            const QString target = QDir(mapDir).filePath(L("spawnSelectImagePyramid.zip"));
            QString error;
            if (!writeWorldPyramid(doc->world(), pyramidImage, target, &error))
                throw Error(InternalError, QStringLiteral("Could not create spawnSelectImagePyramid.zip: %1").arg(error));
            written << nativePath(target);
        }
        r.insert(L("luaWarnings"), QJsonArray::fromStringList(luaWarnings));
        LuaWriter writer;
        if (!writer.writeFishingZones(doc->world(), modDir, mapName, false))
            throw Error(InternalError, QStringLiteral("Could not export the fishing zones: %1").arg(writer.errorString()));
        r.insert(L("modDir"), nativePath(modDir));
        r.insert(L("metadataFiles"), QJsonArray::fromStringList(written));
        r.insert(L("fishingWarnings"), QJsonArray::fromStringList(writer.warnings()));
        return r;
    });

    // ---- InGameMap (tecla M)
    s->addMethod(L("worldmap.generate"), L("InGameMap: Generate Building/Tree/Water/Road features for all or some cells (one undo step)."), true,
                 schemaObject(props({{"features", T("array", "building, tree, water, road (default all)")},
                                     {"cells", T("array", "\"all\" (default) or [[x,y],...]")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        QStringList features = stringListParam(p, "features");
        if (features.isEmpty())
            features << L("building") << L("tree") << L("water") << L("road");
        QList<InGameMapFeatureGenerator::FeatureType> types;
        for (const QString &f : features) {
            if (f == QLatin1String("building")) types << InGameMapFeatureGenerator::FeatureBuilding;
            else if (f == QLatin1String("tree")) types << InGameMapFeatureGenerator::FeatureTree;
            else if (f == QLatin1String("water")) types << InGameMapFeatureGenerator::FeatureWater;
            else if (f == QLatin1String("road")) types << InGameMapFeatureGenerator::FeatureRoad;
            else throw Error(InvalidParams, QStringLiteral("Unknown feature '%1' (building, tree, water, road)").arg(f));
        }
        bool all = true;
        const QList<WorldCell*> cells = cellsParam(world, p, "cells", &all);
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Generate %1 features for %2").arg(features.join(L(", ")),
                                                                                  all ? L("all cells") : QStringLiteral("%1 cell(s)").arg(cells.size())));
        auto countFeatures = [world]() {
            int n = 0;
            for (WorldCell *cell : world->cells())
                n += cell->inGameMap().features().size();
            return n;
        };
        const int before = countFeatures();
        const QList<WorldCell*> oldSelection = doc->selectedCells();
        if (!all)
            doc->setSelectedCells(cells);
        QList<ClosedDialog> closed;
        QStringList errors;
        for (InGameMapFeatureGenerator::FeatureType type : types) {
            InGameMapFeatureGenerator generator;
            bool generated = false;
            runWithoutDialogs([&]() {
                generated = generator.generateWorld(doc, all ? InGameMapFeatureGenerator::GenerateAll
                                                             : InGameMapFeatureGenerator::GenerateSelected, type);
            }, &closed);
            if (!generated && !generator.errorString().isEmpty())
                errors << generator.errorString();
        }
        if (!all)
            doc->setSelectedCells(oldSelection);
        QJsonObject r;
        r.insert(L("featuresBefore"), before);
        r.insert(L("featuresAfter"), countFeatures());
        r.insert(L("errors"), QJsonArray::fromStringList(errors));
        QStringList failures;
        for (const ClosedDialog &c : closed)
            failures += c.items;
        r.insert(L("failures"), QJsonArray::fromStringList(failures));
        return r;
    });

    s->addMethod(L("worldmap.write"), L("Write Worldmap (worldmap.xml + .bin, non-forest features) and optionally Worldmap-Forest into outDir."), false,
                 schemaObject(props({{"outDir", T("string")}, {"worldmap", T("boolean", "Default true")},
                                     {"forest", T("boolean", "Also write worldmap-forest.xml, forest.png and pyramid (default false)")}}),
                              req({"outDir"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const QString outDir = absolutePath(p, "outDir");
        const bool worldmap = boolParam(p, "worldmap", true);
        const bool forest = boolParam(p, "forest", false);
        if (!worldmap && !forest)
            throw Error(InvalidParams, QStringLiteral("Nothing to write"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Write %1 into %2").arg(worldmap && forest ? L("worldmap and forest") : worldmap ? L("worldmap") : L("forest"), nativePath(outDir)));
        QDir().mkpath(outDir);
        QJsonArray files;
        if (worldmap) {
            const QString xml = QDir(outDir).filePath(L("worldmap.xml"));
            QString error;
            if (!WorldEdBridgeExports::writeInGameMapFiles(doc->world(), xml, InGameMapFeatureScope::NonForestFeatures, &error))
                throw Error(InternalError, QStringLiteral("Worldmap not written: %1").arg(error));
            doc->setInGameMapXMLFileName(xml);
            Preferences::instance()->setWorldMapXMLFile(xml);
            files.append(nativePath(xml));
            files.append(nativePath(xml + L(".bin")));
        }
        if (forest) {
            QStringList written;
            QString error;
            if (!WorldEdBridgeExports::writeInGameMapForest(doc->world(), outDir, &written, &error))
                throw Error(InternalError, QStringLiteral("Worldmap-Forest not written: %1").arg(error));
            for (const QString &f : written)
                files.append(nativePath(f));
        }
        QJsonObject r;
        r.insert(L("files"), files);
        return r;
    });

    // ---- images
    s->addMethod(L("world.createImage"), L("Create World Image (PNG of the game map) from generated lots and MapToPNG.txt."), false,
                 schemaObject(props({{"path", T("string", "Output .png")}, {"lotsDir", T("string", "Default: the world's lots folder")},
                                     {"rulesFile", T("string", "MapToPNG.txt (default: the app's)")},
                                     {"cellSize", T("integer", "256 (default) or 300")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const QString path = absolutePath(p, "path");
        if (!path.endsWith(L(".png"), Qt::CaseInsensitive))
            throw Error(InvalidParams, QStringLiteral("path must end with .png"));
        QString lotsDir = optionalAbsolutePath(p, "lotsDir");
        if (lotsDir.isEmpty())
            lotsDir = doc->world()->getGenerateLotsSettings().exportDir;
        if (lotsDir.isEmpty() || !QDir(lotsDir).exists())
            throw Error(NotFound, QStringLiteral("Lots folder not found: %1 (run lots.generate or pass lotsDir)").arg(nativePath(lotsDir)));
        QString rules = optionalAbsolutePath(p, "rulesFile");
        if (rules.isEmpty())
            rules = Preferences::instance()->appConfigPath(L("MapToPNG.txt"));
        if (!QFileInfo::exists(rules))
            throw Error(NotFound, QStringLiteral("MapToPNG.txt not found: %1").arg(nativePath(rules)));
        const int cellSize = intParam(p, "cellSize", 256);
        if (cellSize != 256 && cellSize != 300)
            throw Error(InvalidParams, QStringLiteral("cellSize must be 256 or 300"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Image of %1 -> %2").arg(nativePath(lotsDir), nativePath(path)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        const QDateTime start = QDateTime::currentDateTime().addSecs(-1);
        QList<ClosedDialog> closed;
        InGameMapImageDialog dialog(gWindow);
        QLineEdit *input = dialog.findChild<QLineEdit*>(L("inputMapPath"));
        QLineEdit *rulesEdit = dialog.findChild<QLineEdit*>(L("rulesFilePath"));
        QLineEdit *output = dialog.findChild<QLineEdit*>(L("outputImagePath"));
        QRadioButton *radio = dialog.findChild<QRadioButton*>(cellSize == 256 ? L("radioButton256") : L("radioButton300"));
        QPushButton *button = dialog.findChild<QPushButton*>(L("buttonCreateImage"));
        if (!input || !rulesEdit || !output || !radio || !button)
            throw Error(InternalError, QStringLiteral("Create World Image controls not found"));
        input->setText(QDir::toNativeSeparators(lotsDir));
        rulesEdit->setText(QDir::toNativeSeparators(rules));
        output->setText(QDir::toNativeSeparators(path));
        radio->setChecked(true);
        runWithoutDialogs([&]() { button->click(); }, &closed);
        const QFileInfo out(path);
        if (!out.exists() || out.lastModified() < start)
            throw Error(InternalError, QStringLiteral("No image written. %1").arg(closedText(closed)));
        QImageReader reader(path);
        QJsonObject r;
        r.insert(L("path"), nativePath(path));
        r.insert(L("width"), reader.size().width());
        r.insert(L("height"), reader.size().height());
        return r;
    });

    s->addMethod(L("buildings.toPng"), L("Buildings To PNG: image of the world with buildings, water, trees, zones, BMP images."), false,
                 schemaObject(props({{"path", T("string", "Output .png")}, {"buildings", T("boolean", "Default true")},
                                     {"water", T("boolean")}, {"trees", T("boolean")}, {"onlyTrees", T("boolean")},
                                     {"bmpImages", T("boolean")}, {"zones", T("boolean")}, {"color", T("string", "Building color #rrggbb")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const QString path = absolutePath(p, "path");
        QColor color;
        if (p.contains(L("color")))
            color = colorParam(p, "color");
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Buildings PNG -> %1").arg(nativePath(path)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        const QDateTime start = QDateTime::currentDateTime().addSecs(-1);
        PNGBuildingDialog dialog(doc->world(), gWindow);
        QLineEdit *edit = dialog.findChild<QLineEdit*>(L("pngEdit"));
        if (!edit)
            throw Error(InternalError, QStringLiteral("Buildings To PNG controls not found"));
        edit->setText(QDir::toNativeSeparators(path));
        const std::pair<const char *, const char *> boxes[] = {
            {"buildings", "buildingsCheckBox"}, {"water", "waterCheckBox"}, {"trees", "treesCheckBox"},
            {"onlyTrees", "onlyTreesCheckBox"}, {"bmpImages", "bmpImagesCheckBox"}, {"zones", "zonesCheckBox"}};
        for (const auto &b : boxes) {
            if (!p.contains(L(b.first)))
                continue;
            if (QCheckBox *box = dialog.findChild<QCheckBox*>(L(b.second)))
                box->setChecked(boolParam(p, b.first, false));
        }
        if (color.isValid()) {
            if (Tiled::Internal::ColorButton *button = dialog.findChild<Tiled::Internal::ColorButton*>(L("color")))
                button->setColor(color);
        }
        QList<ClosedDialog> closed;
        runWithoutDialogs([&]() { static_cast<QDialog&>(dialog).accept(); }, &closed);
        const QFileInfo out(path);
        if (!out.exists() || out.lastModified() < start)
            throw Error(InternalError, QStringLiteral("No image written. %1").arg(closedText(closed)));
        QJsonObject r;
        r.insert(L("path"), nativePath(path));
        return r;
    });

    s->addMethod(L("zones.toPng"), L("Zones To PNG: image of the world's zones of the chosen types, each in its color."), false,
                 schemaObject(props({{"path", T("string", "Output .png")}, {"types", T("array", "Object types (default all)")},
                                     {"colors", T("object", "{type: #rrggbb}")}, {"background", T("string", "#rrggbb or transparent")}}),
                              req({"path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const QString path = absolutePath(p, "path");
        QStringList types = stringListParam(p, "types");
        for (const QString &t : types)
            requireObjectType(doc->world(), t);
        const QJsonObject colors = p.value(L("colors")).toObject();
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Zones PNG -> %1").arg(nativePath(path)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        const QDateTime start = QDateTime::currentDateTime().addSecs(-1);
        PNGZonesDialog dialog(doc->world(), gWindow);
        QLineEdit *edit = dialog.findChild<QLineEdit*>(L("pngEdit"));
        QListWidget *list = dialog.findChild<QListWidget*>(L("listWidget"));
        if (!edit || !list)
            throw Error(InternalError, QStringLiteral("Zones To PNG controls not found"));
        edit->setText(QDir::toNativeSeparators(path));
        for (int i = 0; i < list->count(); ++i) {
            QListWidgetItem *item = list->item(i);
            const bool on = types.isEmpty() || types.contains(item->text());
            item->setCheckState(on ? Qt::Checked : Qt::Unchecked);
            if (colors.contains(item->text())) {
                const QColor c(colors.value(item->text()).toString());
                if (!c.isValid())
                    throw Error(InvalidParams, QStringLiteral("Bad color for %1").arg(item->text()));
                item->setData(Qt::DecorationRole, c);
            }
        }
        const QString background = stringParam(p, "background", QString());
        if (!background.isEmpty()) {
            QCheckBox *transparent = dialog.findChild<QCheckBox*>(L("imageTransparentBG"));
            Tiled::Internal::ColorButton *bg = dialog.findChild<Tiled::Internal::ColorButton*>(L("imageBGButton"));
            if (background == QLatin1String("transparent")) {
                if (transparent)
                    transparent->setChecked(true);
            } else {
                const QColor c(background);
                if (!c.isValid())
                    throw Error(InvalidParams, QStringLiteral("background must be #rrggbb or transparent"));
                if (transparent)
                    transparent->setChecked(false);
                if (bg)
                    bg->setColor(c);
            }
        }
        QList<ClosedDialog> closed;
        runWithoutDialogs([&]() { static_cast<QDialog&>(dialog).accept(); }, &closed);
        const QFileInfo out(path);
        if (!out.exists() || out.lastModified() < start)
            throw Error(InternalError, QStringLiteral("No image written. %1").arg(closedText(closed)));
        QJsonObject r;
        r.insert(L("path"), nativePath(path));
        return r;
    });
}

// ---- map export extras: Lua files, BMP <-> TMX, zombie spawn map, pyramid

QByteArray encodeImage(const QImage &image, const QString &path)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, imageFormatForPath(path).constData()))
        throw Error(InternalError, QStringLiteral("Could not encode %1").arg(nativePath(path)));
    return bytes;
}

FileVersion fileVersion(const QString &path, const QByteArray &after)
{
    FileVersion f;
    f.path = path;
    QFile file(path);
    f.existed = file.exists();
    if (f.existed && file.open(QIODevice::ReadOnly))
        f.before = file.readAll();
    f.after = after;
    return f;
}

QJsonObject luaFilesJson(World *world)
{
    const LuaSettings &ls = world->getLuaSettings();
    QJsonObject o;
    o.insert(L("spawnPoints"), nativePath(ls.spawnPointsFile));
    o.insert(L("objects"), nativePath(ls.worldObjectsFile));
    o.insert(L("roomTones"), nativePath(ls.roomTonesFile));
    return o;
}

void registerExportMethods(Server *s)
{
    s->addMethod(L("world.luaFiles"), L("Get or set the Lua files the world writes: spawnPoints (spawnpoints.lua) and objects "
                                        "(objects.lua) on every world.save, roomTones on lua.write. Empty string turns one off. Undoable."), true,
                 schemaObject(props({{"spawnPoints", T("string")}, {"objects", T("string")}, {"roomTones", T("string")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        LuaSettings ls = doc->world()->getLuaSettings();
        auto take = [&](const char *key, QString *field) {
            if (!p.contains(L(key)))
                return;
            *field = optionalAbsolutePath(p, key);
        };
        take("spawnPoints", &ls.spawnPointsFile);
        take("objects", &ls.worldObjectsFile);
        take("roomTones", &ls.roomTonesFile);
        if (ls != doc->world()->getLuaSettings()) {
            if (ctx.dryRun)
                return dryRunResult(QStringLiteral("Change the world's Lua files"));
            doc->changeLuaSettings(ls);
        }
        return luaFilesJson(doc->world());
    });

    s->addMethod(L("lua.write"), L("Write spawnpoints.lua, objects.lua or the room tones Lua now, with no dialog. "
                                   "path defaults to the file set in world.luaFiles."), false,
                 schemaObject(props({{"kind", T("string", "spawnPoints, objects or roomTones")}, {"path", T("string")}}),
                              req({"kind"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        const QString kind = stringParam(p, "kind").toLower();
        const LuaSettings &ls = world->getLuaSettings();
        QString path = optionalAbsolutePath(p, "path");
        if (kind == QLatin1String("spawnpoints")) {
            if (path.isEmpty()) path = ls.spawnPointsFile;
        } else if (kind == QLatin1String("objects")) {
            if (path.isEmpty()) path = ls.worldObjectsFile;
        } else if (kind == QLatin1String("roomtones")) {
            if (path.isEmpty()) path = ls.roomTonesFile;
        } else {
            throw Error(InvalidParams, QStringLiteral("kind must be spawnPoints, objects or roomTones"));
        }
        if (path.isEmpty())
            throw Error(InvalidParams, QStringLiteral("No file: pass path or set it with world.luaFiles"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Write %1 to %2").arg(kind, nativePath(path)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        LuaWriter writer;
        bool done;
        if (kind == QLatin1String("spawnpoints"))
            done = writer.writeSpawnPoints(world, path);
        else if (kind == QLatin1String("objects"))
            done = writer.writeWorldObjects(world, path);
        else
            done = writer.writeRoomTones(world, path);
        if (!done)
            throw Error(InternalError, QStringLiteral("Could not write %1: %2").arg(nativePath(path), writer.errorString()));
        QJsonObject r;
        r.insert(L("path"), nativePath(path));
        if (kind == QLatin1String("spawnpoints"))
            r.insert(L("spawnPoints"), countSpawnPoints(world));
        r.insert(L("warnings"), QJsonArray::fromStringList(writer.warnings()));
        return r;
    });

    s->addMethod(L("bmp.add"), L("Add a world BMP image (BMP To TMX source) at cell x,y. create:true writes a new black "
                                 "image of w x h cells (and its _veg image). One undo step."), true,
                 schemaObject(props({{"path", T("string", ".png or .bmp")}, {"x", T("integer", "Cell")}, {"y", T("integer", "Cell")},
                                     {"create", T("boolean")}, {"w", T("integer", "Cells, with create")},
                                     {"h", T("integer", "Cells, with create")}}), req({"path", "x", "y"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        const QString path = absolutePath(p, "path");
        const int x = intParam(p, "x"), y = intParam(p, "y");
        const int cellSize = world->cellSize();
        const bool create = boolParam(p, "create", false);
        QVector<FileVersion> files;
        int w = 0, h = 0;
        if (create) {
            w = intParam(p, "w", 1);
            h = intParam(p, "h", 1);
            if (w < 1 || h < 1)
                throw Error(InvalidParams, QStringLiteral("w and h must be at least 1"));
            if (QFileInfo::exists(path))
                throw Error(InvalidParams, QStringLiteral("%1 exists: drop create to add it").arg(nativePath(path)));
            QImage image(w * cellSize, h * cellSize, QImage::Format_RGB32);
            image.fill(Qt::black);
            files << fileVersion(path, encodeImage(image, path));
            const QString veg = vegetationPath(path);
            if (!QFileInfo::exists(veg))
                files << fileVersion(veg, encodeImage(image, veg));
        } else {
            QImageReader reader(path);
            const QSize size = reader.size();
            if (!size.isValid())
                throw Error(NotFound, QStringLiteral("Could not read %1").arg(nativePath(path)));
            if (size.width() % cellSize || size.height() % cellSize)
                throw Error(InvalidParams, QStringLiteral("Image size %1x%2 is not a multiple of %3")
                            .arg(size.width()).arg(size.height()).arg(cellSize));
            w = size.width() / cellSize;
            h = size.height() / cellSize;
        }
        if (x < 0 || y < 0 || x + w > world->width() || y + h > world->height())
            throw Error(OutOfBounds, QStringLiteral("BMP %1x%2 cells at %3,%4 does not fit the world").arg(w).arg(h).arg(x).arg(y));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Add BMP %1 (%2x%3 cells) at %4,%5").arg(nativePath(path)).arg(w).arg(h).arg(x).arg(y));
        doc->undoStack()->beginMacro(QStringLiteral("Add BMP"));
        if (!files.isEmpty())
            doc->undoStack()->push(new FileContentsCommand(QStringLiteral("Create BMP"), files));
        doc->insertBMP(world->bmps().size(), new WorldBMP(world, x, y, w, h, path));
        doc->undoStack()->endMacro();
        QJsonObject r;
        r.insert(L("index"), world->bmps().size() - 1);
        r.insert(L("path"), nativePath(path));
        r.insert(L("w"), w);
        r.insert(L("h"), h);
        return r;
    });

    s->addMethod(L("bmp.remove"), L("Remove a world BMP image from the world (the file stays). Undoable."), true,
                 schemaObject(props({{"index", T("integer", "From bmp.list")}}), req({"index"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const int index = intParam(p, "index");
        if (index < 0 || index >= doc->world()->bmps().size())
            throw Error(NotFound, QStringLiteral("No BMP %1").arg(index));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Remove BMP %1").arg(index));
        doc->removeBMP(doc->world()->bmps().at(index));
        return ok();
    });

    s->addMethod(L("bmp.toTmx"), L("BMP To TMX with no dialog: build the .tmx of every cell (or the listed cells) from the world "
                                   "BMP images, Rules.txt and Blends.txt. assignMaps (default true) links each new .tmx to its cell."), true,
                 schemaObject(props({{"cells", T("array", "\"all\" (default) or [[x,y],...]")},
                                     {"exportDir", T("string", "Folder for the .tmx files (default the world's)")},
                                     {"rulesFile", T("string")}, {"blendsFile", T("string")}, {"mapbaseFile", T("string")},
                                     {"assignMaps", T("boolean")}, {"updateExisting", T("boolean", "Keep other layers of existing .tmx")},
                                     {"metadataOnly", T("boolean")}, {"repairUnknownColors", T("boolean")},
                                     {"warnUnknownColors", T("boolean")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        if (world->bmps().isEmpty())
            throw Error(InvalidParams, QStringLiteral("The world has no BMP image (use bmp.add)"));
        bool all = true;
        const QList<WorldCell*> cells = cellsParam(world, p, "cells", &all);
        BMPToTMXSettings settings = world->getBMPToTMXSettings();
        const QString exportDir = optionalAbsolutePath(p, "exportDir");
        if (!exportDir.isEmpty())
            settings.exportDir = exportDir;
        const QString rules = optionalAbsolutePath(p, "rulesFile");
        if (!rules.isEmpty()) settings.rulesFile = rules;
        const QString blends = optionalAbsolutePath(p, "blendsFile");
        if (!blends.isEmpty()) settings.blendsFile = blends;
        const QString mapbase = optionalAbsolutePath(p, "mapbaseFile");
        if (!mapbase.isEmpty()) settings.mapbaseFile = mapbase;
        settings.assignMapsToWorld = boolParam(p, "assignMaps", true);
        settings.updateExisting = boolParam(p, "updateExisting", settings.updateExisting);
        settings.metadataOnly = boolParam(p, "metadataOnly", false);
        settings.repairUnknownColors = boolParam(p, "repairUnknownColors", settings.repairUnknownColors);
        settings.warnUnknownColors = boolParam(p, "warnUnknownColors", settings.warnUnknownColors);
        if (settings.exportDir.isEmpty() && !settings.metadataOnly)
            throw Error(InvalidParams, QStringLiteral("No .tmx folder: pass exportDir"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("BMP To TMX for %1 into %2")
                                .arg(all ? QStringLiteral("every cell") : QStringLiteral("%1 cell(s)").arg(cells.size()))
                                .arg(nativePath(settings.exportDir)));
        if (!settings.exportDir.isEmpty())
            QDir().mkpath(settings.exportDir);
        if (settings != world->getBMPToTMXSettings())
            doc->changeBMPToTMXSettings(settings);
        const QList<WorldCell*> oldSelection = doc->selectedCells();
        if (!all)
            doc->setSelectedCells(cells);
        const QDateTime start = QDateTime::currentDateTime().addSecs(-1);
        QList<ClosedDialog> closed;
        bool done = false;
        runWithoutDialogs([&]() {
            done = BMPToTMX::instance()->generateWorld(doc, all ? BMPToTMX::GenerateAll : BMPToTMX::GenerateSelected);
        }, &closed);
        if (!all)
            doc->setSelectedCells(oldSelection);
        if (!done)
            throw Error(InternalError, QStringLiteral("BMP To TMX failed: %1 %2")
                        .arg(BMPToTMX::instance()->errorString(), closedText(closed)));
        QJsonObject r;
        r.insert(L("files"), QJsonArray::fromStringList(settings.exportDir.isEmpty() ? QStringList()
                                                        : filesWrittenSince(settings.exportDir, start)));
        if (!closed.isEmpty())
            r.insert(L("warnings"), closedJson(closed));
        return r;
    });

    s->addMethod(L("tmx.toBmp"), L("TMX To BMP with no dialog: rewrite the world BMP images from the cells' .tmx."), true,
                 schemaObject(props({{"cells", T("array", "\"all\" (default) or [[x,y],...]")},
                                     {"main", T("boolean", "Ground image (default true)")},
                                     {"vegetation", T("boolean", "Vegetation image (default true)")},
                                     {"buildings", T("boolean", "Buildings image (default false)")},
                                     {"buildingsFile", T("string")}})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        bool all = true;
        const QList<WorldCell*> cells = cellsParam(world, p, "cells", &all);
        TMXToBMPSettings settings = world->getTMXToBMPSettings();
        settings.doMain = boolParam(p, "main", true);
        settings.doVegetation = boolParam(p, "vegetation", true);
        settings.doBuildings = boolParam(p, "buildings", false);
        const QString bldg = optionalAbsolutePath(p, "buildingsFile");
        if (!bldg.isEmpty())
            settings.buildingsFile = bldg;
        if (settings.doBuildings && settings.buildingsFile.isEmpty())
            throw Error(InvalidParams, QStringLiteral("buildings:true needs buildingsFile"));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("TMX To BMP for %1").arg(all ? QStringLiteral("every cell")
                                                                         : QStringLiteral("%1 cell(s)").arg(cells.size())));
        if (settings != world->getTMXToBMPSettings())
            doc->changeTMXToBMPSettings(settings);
        if (!TMXToBMP::hasInstance())
            new TMXToBMP();
        const QList<WorldCell*> oldSelection = doc->selectedCells();
        if (!all)
            doc->setSelectedCells(cells);
        QList<ClosedDialog> closed;
        bool done = false;
        runWithoutDialogs([&]() {
            done = TMXToBMP::instance().generateWorld(doc, all ? TMXToBMP::GenerateAll : TMXToBMP::GenerateSelected);
        }, &closed);
        if (!all)
            doc->setSelectedCells(oldSelection);
        if (!done)
            throw Error(InternalError, QStringLiteral("TMX To BMP failed: %1 %2")
                        .arg(TMXToBMP::instance().errorString(), closedText(closed)));
        QJsonObject r = ok();
        if (!closed.isEmpty())
            r.insert(L("warnings"), closedJson(closed));
        return r;
    });

    s->addMethod(L("spawnmap.paint"), L("Paint zombie density on the world's zombie spawn map (one pixel per chunk; 0 = none, "
                                        "255 = most). Rect in cell squares inside cell, or the whole cell. Creates the image "
                                        "if missing (pass path the first time). Undoable."), true,
                 schemaObject(props({{"cell", T("array", "[x,y]")}, {"x", T("integer")}, {"y", T("integer")},
                                     {"w", T("integer")}, {"h", T("integer")},
                                     {"value", T("integer", "0-255")}, {"path", T("string", "Spawn map image; default the world's")}}),
                              req({"cell", "value"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        World *world = doc->world();
        const QPoint cellPos = cellParam(p);
        requireCell(world, cellPos);
        const int value = intParam(p, "value");
        if (value < 0 || value > 255)
            throw Error(InvalidParams, QStringLiteral("value must be 0-255"));
        GenerateLotsSettings gls = world->getGenerateLotsSettings();
        QString path = optionalAbsolutePath(p, "path");
        if (path.isEmpty())
            path = gls.zombieSpawnMap;
        if (path.isEmpty())
            throw Error(InvalidParams, QStringLiteral("The world has no zombie spawn map: pass path"));
        const int perCell = world->geometry().chunksPerCell;
        const int chunk = world->cellSize() / perCell;
        QImage image;
        if (QFileInfo::exists(path)) {
            image = QImage(path).convertToFormat(QImage::Format_RGB32);
            if (image.isNull())
                throw Error(InternalError, QStringLiteral("Could not read %1").arg(nativePath(path)));
        } else {
            image = QImage(world->width() * perCell, world->height() * perCell, QImage::Format_RGB32);
            image.fill(Qt::black);
        }
        if (image.width() < world->width() * perCell || image.height() < world->height() * perCell)
            throw Error(InvalidParams, QStringLiteral("Spawn map is %1x%2, the world needs %3x%4")
                        .arg(image.width()).arg(image.height()).arg(world->width() * perCell).arg(world->height() * perCell));
        QRect squares(0, 0, world->cellSize(), world->cellSize());
        if (p.contains(L("x")) || p.contains(L("w")))
            squares = QRect(intParam(p, "x", 0), intParam(p, "y", 0), intParam(p, "w", 1), intParam(p, "h", 1))
                    & QRect(0, 0, world->cellSize(), world->cellSize());
        if (squares.isEmpty())
            throw Error(OutOfBounds, QStringLiteral("Rect is outside the cell"));
        const QRect chunks(QPoint(squares.left() / chunk, squares.top() / chunk),
                           QPoint(squares.right() / chunk, squares.bottom() / chunk));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Paint %1 chunk(s) with %2").arg(chunks.width() * chunks.height()).arg(value));
        const QRgb rgb = qRgb(value, value, value);
        for (int cy = chunks.top(); cy <= chunks.bottom(); ++cy)
            for (int cx = chunks.left(); cx <= chunks.right(); ++cx)
                image.setPixel(cellPos.x() * perCell + cx, cellPos.y() * perCell + cy, rgb);
        doc->undoStack()->beginMacro(QStringLiteral("Paint Zombie Spawn Map"));
        doc->undoStack()->push(new FileContentsCommand(QStringLiteral("Paint Zombie Spawn Map"),
                                                       {fileVersion(path, encodeImage(image, path))}));
        if (gls.zombieSpawnMap != path) {
            gls.zombieSpawnMap = path;
            doc->changeGenerateLotsSettings(gls);
        }
        doc->undoStack()->endMacro();
        QJsonObject r;
        r.insert(L("path"), nativePath(path));
        r.insert(L("chunks"), chunks.width() * chunks.height());
        return r;
    });

    s->addMethod(L("worldmap.pyramid"), L("Create an image pyramid .zip (spawnSelectImagePyramid.zip or the in-game map) from a PNG "
                                          "of the whole world, e.g. from world.createImage."), false,
                 schemaObject(props({{"image", T("string", ".png of the whole world")}, {"path", T("string", "Output .zip")}}),
                              req({"image", "path"})),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        WorldDocument *doc = requireWorld();
        const QString image = absolutePath(p, "image");
        const QString path = absolutePath(p, "path");
        if (!QFileInfo::exists(image))
            throw Error(NotFound, QStringLiteral("Image not found: %1").arg(nativePath(image)));
        if (ctx.dryRun)
            return dryRunResult(QStringLiteral("Pyramid of %1 -> %2").arg(nativePath(image), nativePath(path)));
        QString error;
        if (!writeWorldPyramid(doc->world(), image, path, &error))
            throw Error(InternalError, QStringLiteral("Could not create the pyramid: %1").arg(error));
        QJsonObject r;
        r.insert(L("path"), nativePath(path));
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
        WorldDocument *doc = currentWorldDoc();
        return doc ? doc->undoStack() : nullptr;
    });
    server->setCaptureProvider(captureView);
    server->setInfoProvider([]() {
        QJsonObject o;
        WorldDocument *doc = currentWorldDoc();
        o.insert(QStringLiteral("activeDoc"), doc ? QDir::toNativeSeparators(doc->fileName()) : QString());
        o.insert(QStringLiteral("docCount"), DocumentManager::instance()->documentCount());
        if (doc) {
            o.insert(QStringLiteral("worldWidth"), doc->world()->width());
            o.insert(QStringLiteral("worldHeight"), doc->world()->height());
        }
        return o;
    });
    registerMethods(server);
    registerExportMethods(server);
    PzBridge::registerWorldEdPathMethods(server, []() {
        QStringList files;
        for (Document *doc : DocumentManager::instance()->documents()) {
            WorldDocument *worldDoc = doc->asWorldDocument();
            if (worldDoc && !worldDoc->fileName().isEmpty() && QFileInfo(worldDoc->fileName()).isFile())
                files << worldDoc->fileName();
        }
        return files;
    });
    // Names from the API plan for methods that were implemented under another name.
    server->addAlias(QStringLiteral("doc.open"), QStringLiteral("world.open"));
    server->addAlias(QStringLiteral("doc.save"), QStringLiteral("world.save"));
    if (!server->start())
        return server;
    Dock *dock = new Dock(server, window);
    window->addDockWidget(Qt::RightDockWidgetArea, dock);
    return server;
}
