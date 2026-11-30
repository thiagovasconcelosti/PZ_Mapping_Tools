#include "tilesreloadbridge.h"

#include "preferences.h"
#include "tilemetainfomgr.h"
#include "tilesetmanager.h"

#include <QAction>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QStatusBar>

using namespace Tiled::Internal;

namespace PzBridge {

QJsonObject reloadTiles(bool all, const QStringList &names)
{
    QElapsedTimer timer;
    timer.start();
    const TilesetManager::RescanResult r =
            TilesetManager::instance()->rescanTiles(all, names);
    QJsonObject o;
    o.insert(QStringLiteral("added"), QJsonArray::fromStringList(r.added));
    o.insert(QStringLiteral("reloaded"), QJsonArray::fromStringList(r.reloaded));
    o.insert(QStringLiteral("missing"), QJsonArray::fromStringList(r.missing));
    o.insert(QStringLiteral("addedCount"), r.added.size());
    o.insert(QStringLiteral("reloadedCount"), r.reloaded.size());
    o.insert(QStringLiteral("missingCount"), r.missing.size());
    o.insert(QStringLiteral("tileDefinitionFiles"), r.tileDefinitionFiles);
    o.insert(QStringLiteral("tilesetCount"), TileMetaInfoMgr::instance()->tilesets().size());
    o.insert(QStringLiteral("tilesDirectory"),
             QDir::toNativeSeparators(Preferences::instance()->tilesDirectory()));
    o.insert(QStringLiteral("elapsedMs"), int(timer.elapsed()));
    return o;
}

void registerTilesReloadMethods(Server *s)
{
    QJsonObject props;
    props.insert(QStringLiteral("all"), schemaType("boolean",
        QStringLiteral("Reload every sheet, not only new or changed ones (default false)")));
    QJsonObject names = schemaType("array",
        QStringLiteral("Sheet names to reload even if their file date did not change"));
    names.insert(QStringLiteral("items"), schemaType("string"));
    props.insert(QStringLiteral("names"), names);
    s->addMethod(QStringLiteral("tiles.reload"),
                 QStringLiteral("Read the Tiles folders again without restarting: adds new PNG sheets, "
                                "reloads sheets changed since the last reload (or all / the named ones), "
                                "retries missing sheets and re-reads the tile properties (.tiles). "
                                "Tilesets.txt is not changed."),
                 false, schemaObject(props),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        QStringList list;
        for (const QJsonValue &v : p.value(QStringLiteral("names")).toArray())
            if (!v.toString().isEmpty())
                list += v.toString();
        if (ctx.dryRun) {
            QJsonObject o;
            o.insert(QStringLiteral("dryRun"), true);
            return o;
        }
        return reloadTiles(boolParam(p, "all", false), list);
    });
    s->addAlias(QStringLiteral("tileset.reload"), QStringLiteral("tiles.reload"));
    s->addAlias(QStringLiteral("tiles.rescan"), QStringLiteral("tiles.reload"));
    s->addAlias(QStringLiteral("tileset.rescan"), QStringLiteral("tiles.reload"));
}

void addTilesReloadAction(QMainWindow *window)
{
    if (!window || !window->menuBar())
        return;
    QMenu *menu = window->findChild<QMenu*>(QStringLiteral("menuTools"));
    if (!menu)
        menu = window->menuBar()->addMenu(QObject::tr("&Tiles"));
    QAction *action = new QAction(QObject::tr("Reload Tiles (new/changed sheets)"), window);
    action->setObjectName(QStringLiteral("actionReloadTiles"));
    action->setToolTip(QObject::tr("Read the Tiles folders and .tiles files again without restarting"));
    QObject::connect(action, &QAction::triggered, window, [window]() {
        const QJsonObject r = reloadTiles(false, QStringList());
        if (window->statusBar())
            window->statusBar()->showMessage(
                    QObject::tr("Tiles reloaded: %1 new, %2 reloaded, %3 missing")
                    .arg(r.value(QStringLiteral("addedCount")).toInt())
                    .arg(r.value(QStringLiteral("reloadedCount")).toInt())
                    .arg(r.value(QStringLiteral("missingCount")).toInt()),
                    8000);
    });
    menu->addSeparator();
    menu->addAction(action);
}

} // namespace PzBridge
