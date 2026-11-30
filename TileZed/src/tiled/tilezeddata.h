#ifndef TILEZEDDATA_H
#define TILEZEDDATA_H

#include <QImage>
#include <QJsonObject>

namespace PzBridge {
class Server;

void registerDataMethods(Server *s);
QImage captureChangedView(const QJsonObject &params);

}

#endif // TILEZEDDATA_H
