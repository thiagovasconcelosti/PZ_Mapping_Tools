#include "tilezedlive.h"

#include "pzbridgeserver.h"

#include "documentmanager.h"
#include "mapdocument.h"
#include "mapview.h"
#include "zoomable.h"

#include "maprenderer.h"

#include <QBrush>
#include <QColor>
#include <QDir>
#include <QGraphicsPolygonItem>
#include <QGraphicsScene>
#include <QJsonArray>
#include <QJsonObject>
#include <QPen>
#include <QPointer>
#include <QScrollBar>
#include <QTimer>
#include <cmath>

using namespace PzBridge;

namespace Tiled {
namespace Internal {

namespace {

QString L(const char *s) { return QString::fromLatin1(s); }

bool gHighlight = true;
int gHighlightMs = 1000;

QJsonObject viewJson(MapDocument *doc)
{
    QJsonObject o;
    o.insert(L("path"), QDir::toNativeSeparators(doc->fileName()));
    o.insert(L("level"), doc->currentLevel());
    MapView *view = DocumentManager::instance()->documentView(doc);
    if (!view)
        return o;
    const QPointF scenePos = view->mapToScene(view->viewport()->rect().center());
    const QPointF tile = doc->renderer()->pixelToTileCoords(scenePos, 0);
    o.insert(L("x"), int(std::floor(tile.x())));
    o.insert(L("y"), int(std::floor(tile.y())));
    o.insert(L("scale"), view->zoomable()->scale());
    o.insert(L("active"), doc == DocumentManager::instance()->currentDocument());
    return o;
}

void flash(const QRect &rect, int level)
{
    if (!gHighlight || !rect.isValid())
        return;
    MapDocument *doc = DocumentManager::instance()->currentDocument();
    if (!doc)
        return;
    MapView *view = DocumentManager::instance()->documentView(doc);
    if (!view || !view->scene())
        return;
    const QPolygonF polygon = doc->renderer()->tileToPixelCoords(rect, level);
    QGraphicsPolygonItem *item = new QGraphicsPolygonItem(polygon);
    QPen pen(QColor(255, 196, 0));
    pen.setWidth(2);
    pen.setCosmetic(true);
    item->setPen(pen);
    item->setBrush(QColor(255, 196, 0, 60));
    item->setZValue(1e9);
    QGraphicsScene *scene = view->scene();
    scene->addItem(item);
    // The scene owns the item; the timer dies with the scene.
    QTimer::singleShot(gHighlightMs, scene, [scene, item]() {
        scene->removeItem(item);
        delete item;
    });
}

} // namespace

void registerLiveMethods(Server *s)
{
    s->addMethod(L("view.get"), L("Camera of every open map: center tile (x, y), zoom scale and level."), false,
                 QJsonObject(),
                 [](const QJsonObject &, Context &) -> QJsonValue {
        DocumentManager *docs = DocumentManager::instance();
        QJsonObject r;
        QJsonArray list;
        for (MapDocument *doc : docs->documents())
            list.append(viewJson(doc));
        if (MapDocument *doc = docs->currentDocument()) {
            const QJsonObject active = viewJson(doc);
            for (auto it = active.begin(); it != active.end(); ++it)
                r.insert(it.key(), it.value());
        }
        r.insert(L("docs"), list);
        return r;
    });

    QJsonObject props;
    props.insert(L("enabled"), schemaType("boolean", L("Omit to just read")));
    props.insert(L("ms"), schemaType("integer", L("How long the area stays marked (default 1000)")));
    s->addMethod(L("view.highlight"),
                 L("Flash the area each call changed (on by default). The 'edited' event carries the same rect."),
                 false, schemaObject(props),
                 [](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const bool enabled = boolParam(p, "enabled", gHighlight);
        const int ms = intParam(p, "ms", gHighlightMs);
        if (ms < 100 || ms > 10000)
            throw Error(InvalidParams, QStringLiteral("ms must be 100..10000"));
        if (!ctx.dryRun) {
            gHighlight = enabled;
            gHighlightMs = ms;
        }
        QJsonObject r;
        r.insert(L("enabled"), enabled);
        r.insert(L("ms"), ms);
        return r;
    });

    QObject::connect(s, &Server::edited, s, [](const QRect &rect, int level) { flash(rect, level); });
}

} // namespace Internal
} // namespace Tiled
