#ifndef TILEZEDBRIDGEUTIL_H
#define TILEZEDBRIDGEUTIL_H

#include "pzbridgeserver.h"

#include <QApplication>
#include <QJsonObject>
#include <QJsonValue>
#include <QRect>
#include <QRegion>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include <QPoint>
#include <QHash>
#include <QPair>

#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
inline uint qHash(const QPoint &p, uint seed = 0) noexcept
{
    return qHash(qMakePair(p.x(), p.y()), seed);
}
#endif

#include <initializer_list>
#include <utility>

namespace Tiled {
namespace Internal {
class DocumentManager;
class MainWindow;
class MapDocument;
}
}

namespace PzBridge {
namespace TileZedUtil {

QString L(const char *s);

extern Tiled::Internal::MainWindow *gWindow;
extern bool gFollowEdits;

Tiled::Internal::DocumentManager *docs();
Tiled::Internal::MapDocument *requireDoc();

QString luaQuote(const QString &s);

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

struct LuaRun
{
    QStringList output;
    QJsonValue result;
};

LuaRun runLua(Tiled::Internal::MapDocument *doc, const QString &code, bool apply, const QString &undoText);

QJsonObject props(std::initializer_list<std::pair<const char *, QJsonObject>> list);
QStringList req(std::initializer_list<const char *> list);
QJsonObject T(const char *type, const char *description = nullptr);

void checkRect(Tiled::Internal::MapDocument *doc, int x, int y, int w, int h);
QJsonValue dryRunResult(const QString &what);

void centerOn(Tiled::Internal::MapDocument *doc, int x, int y);
void followEdit(Tiled::Internal::MapDocument *doc, int x, int y);

QJsonObject regionJson(const QRegion &region);

void noteEdit(const QRect &rect, int level = -1);
QRect lastEditRect();
int lastEditLevel();

}
}

#endif // TILEZEDBRIDGEUTIL_H
