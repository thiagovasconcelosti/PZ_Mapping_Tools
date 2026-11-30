// windows.h (pulled in by portablesettings.h) stays in this file only.
#include "worldedpathsbridge.h"

#include "../portablesettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QUndoStack>
#include <QWidget>

namespace PzBridge {

static QJsonObject sharedPathsInfo()
{
    const QString configuration = PortableSettings::sharedConfigurationPath();
    const QString tiles = PortableSettings::sharedTilesPath();
    const QString game = PortableSettings::sharedGamePath();
    QJsonObject o;
    o.insert(QStringLiteral("config"), QDir::toNativeSeparators(configuration));
    o.insert(QStringLiteral("configValid"), PortableSettings::isConfigurationPath(configuration));
    o.insert(QStringLiteral("tiles"), QDir::toNativeSeparators(tiles));
    o.insert(QStringLiteral("tilesValid"), PortableSettings::isTilesPath(tiles));
    o.insert(QStringLiteral("game"), QDir::toNativeSeparators(game));
    o.insert(QStringLiteral("gameValid"), PortableSettings::isGamePath(game));
    o.insert(QStringLiteral("settingsFile"),
             QDir::toNativeSeparators(PortableSettings::sharedSettingsFilePath()));
    return o;
}

void registerWorldEdPathMethods(Server *s, std::function<QStringList()> reopenArguments)
{
    s->addMethod(QStringLiteral("app.paths"),
                 QStringLiteral("Shared paths used by WorldEd, TileZed and BuildingEd (Tiles, config catalogs, game)."),
                 false, QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        return sharedPathsInfo();
    });

    QJsonObject props;
    props.insert(QStringLiteral("tiles"), schemaType("string", QStringLiteral("Folder with tile PNG sheets (or its 1x/2x subfolder)")));
    props.insert(QStringLiteral("config"), schemaType("string", QStringLiteral("Configuration catalogs folder")));
    props.insert(QStringLiteral("game"), schemaType("string", QStringLiteral("Project Zomboid install folder")));
    s->addMethod(QStringLiteral("app.setPaths"),
                 QStringLiteral("Set shared paths for all three editors. Tiles/config changes apply after app.restart."),
                 false, schemaObject(props),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const QString tiles = stringParam(p, "tiles", QString());
        const QString configuration = stringParam(p, "config", QString());
        const QString game = stringParam(p, "game", QString());
        if (!tiles.isEmpty() && !PortableSettings::isTilesPath(tiles))
            throw Error(InvalidParams, QStringLiteral("Not a Tiles folder (no PNG sheets): %1").arg(tiles));
        if (!configuration.isEmpty() && !PortableSettings::isConfigurationPath(configuration))
            throw Error(InvalidParams, QStringLiteral("Not a configuration catalogs folder: %1").arg(configuration));
        if (!game.isEmpty() && !PortableSettings::isGamePath(game))
            throw Error(InvalidParams, QStringLiteral("Not a Project Zomboid install folder: %1").arg(game));
        if (!ctx.dryRun) {
            if (!tiles.isEmpty())
                PortableSettings::setSharedTilesPath(tiles);
            if (!configuration.isEmpty())
                PortableSettings::setSharedConfigurationPath(configuration);
            if (!game.isEmpty())
                PortableSettings::setSharedGamePath(game);
        }
        QJsonObject r = sharedPathsInfo();
        r.insert(QStringLiteral("restartRequired"), !tiles.isEmpty() || !configuration.isEmpty());
        if (ctx.dryRun)
            r.insert(QStringLiteral("dryRun"), true);
        return r;
    });

    QJsonObject restartProps;
    restartProps.insert(QStringLiteral("force"), schemaType("boolean", QStringLiteral("Restart even with unsaved changes (they are lost)")));
    restartProps.insert(QStringLiteral("reopen"), schemaType("boolean", QStringLiteral("Reopen the saved worlds after the restart (default true)")));
    s->addMethod(QStringLiteral("app.restart"),
                 QStringLiteral("Restart WorldEd (same executable), reopening the saved worlds. Refuses with unsaved changes unless force."),
                 false, schemaObject(restartProps),
                 [s, reopenArguments](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const bool force = boolParam(p, "force", false);
        const bool reopen = boolParam(p, "reopen", true);
        QUndoStack *stack = s->undoStack();
        if (!force && stack && !stack->isClean())
            throw Error(Busy, QStringLiteral("Unsaved changes. Save first or pass force=true."));
        QStringList args = QCoreApplication::arguments();
        if (!args.isEmpty())
            args.removeFirst();
        // Files on the old command line are replaced by the worlds open now.
        QStringList kept;
        for (const QString &a : args) {
            if (!QFileInfo(a).isFile())
                kept << a;
        }
        QStringList reopened;
        if (reopen && reopenArguments)
            reopened = reopenArguments();
        kept += reopened;
        if (!ctx.dryRun) {
            QTimer::singleShot(200, qApp, [s, kept, force]() {
                // Normal close first (settings saved, no crash recovery next time).
                if (!s->closeMainWindow(force))
                    return;
                // Same token and inbox for the new instance; port freed first.
                if (s->startReplacement(kept))
                    QCoreApplication::exit(0);
                else if (QWidget *window = s->mainWindow())
                    window->show();
            });
        }
        QJsonObject r;
        r.insert(QStringLiteral("restarting"), !ctx.dryRun);
        QJsonArray files;
        for (const QString &f : reopened)
            files.append(QDir::toNativeSeparators(f));
        r.insert(QStringLiteral("reopen"), files);
        return r;
    });
}

} // namespace PzBridge
