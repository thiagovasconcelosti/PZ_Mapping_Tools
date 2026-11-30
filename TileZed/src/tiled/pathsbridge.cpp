// windows.h (pulled in by portablesettings.h) stays in this file only.
#include "pathsbridge.h"

#include "../portablesettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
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

void registerPathMethods(Server *s)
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
                 QStringLiteral("Set shared paths for all three editors. Tiles changes apply after app.restart."),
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
        return r;
    });

    QJsonObject restartProps;
    restartProps.insert(QStringLiteral("force"), schemaType("boolean", QStringLiteral("Restart even with unsaved changes (they are lost)")));
    restartProps.insert(QStringLiteral("reopen"), schemaType("boolean", QStringLiteral("Reopen the open documents and restore the camera after the restart (default true)")));
    s->addMethod(QStringLiteral("app.restart"),
                 QStringLiteral("Restart this editor (same executable and arguments) and reopen the open documents with their camera. Refuses with unsaved changes unless force."),
                 false, schemaObject(restartProps),
                 [s](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const bool force = boolParam(p, "force", false);
        QUndoStack *stack = s->undoStack();
        if (!force && stack && !stack->isClean()) {
            QJsonObject data;
            data.insert(QStringLiteral("retryable"), false);
            throw Error(Busy, QStringLiteral("Unsaved changes. Save first or pass force=true."), data);
        }
        const bool reopen = boolParam(p, "reopen", true);
        bool sessionSaved = false;
        if (!ctx.dryRun) {
            if (reopen)
                sessionSaved = s->saveSession();
            else
                QFile::remove(Server::sessionFilePath(s->editor()));
            QTimer::singleShot(200, qApp, [s, force]() {
                QStringList args = QCoreApplication::arguments();
                if (!args.isEmpty())
                    args.removeFirst();
                // Normal close first (settings saved, no crash recovery next time).
                if (!s->closeMainWindow(force))
                    return;
                // Frees the port, stops the inbox and hands the same token
                // and inbox to the new instance (it also finds them in
                // config.json and retries the port while this one closes).
                if (s->startReplacement(args))
                    QCoreApplication::exit(0);
                else if (QWidget *window = s->mainWindow())
                    window->show();
            });
        }
        QJsonObject r;
        r.insert(QStringLiteral("restarting"), !ctx.dryRun);
        r.insert(QStringLiteral("sessionSaved"), sessionSaved);
        return r;
    });
}

} // namespace PzBridge
