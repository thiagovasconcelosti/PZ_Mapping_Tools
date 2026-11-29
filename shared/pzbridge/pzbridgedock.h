#ifndef PZBRIDGEDOCK_H
#define PZBRIDGEDOCK_H

#include <QDockWidget>

class QCheckBox;
class QLabel;
class QListWidget;

namespace PzBridge {

class Server;

// Live log of what the AI is doing, with a pause switch.
class Dock : public QDockWidget
{
    Q_OBJECT

public:
    explicit Dock(Server *server, QWidget *parent = nullptr);

private:
    void addLine(const QString &text, bool error);

    Server *mServer;
    QLabel *mStatus;
    QCheckBox *mPause;
    QListWidget *mList;
};

} // namespace PzBridge

#endif // PZBRIDGEDOCK_H
