#include "buildingedbridge.h"

#include "pzbridgedock.h"
#include "pzbridgeserver.h"

#include "BuildingEditor/buildingdocument.h"
#include "BuildingEditor/buildingdocumentmgr.h"
#include "BuildingEditor/buildingeditorwindow.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QTimer>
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
    if (!server->start())
        return server;
    window->addDockWidget(Qt::RightDockWidgetArea, new Dock(server, window));
    return server;
}

} // namespace BuildingEditor
