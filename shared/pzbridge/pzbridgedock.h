#ifndef PZBRIDGEDOCK_H
#define PZBRIDGEDOCK_H

#include <QDockWidget>

class QCheckBox;
class QLabel;
class QListWidget;
class QProgressBar;
class QPushButton;

namespace PzBridge {

class Server;

// Live log of the commands received, with pause, stop and step controls.
class Dock : public QDockWidget
{
    Q_OBJECT

public:
    explicit Dock(Server *server, QWidget *parent = nullptr);

private:
    void addLine(const QString &text, bool error);
    void updateButtons();

    Server *mServer;
    QLabel *mStatus;
    QPushButton *mPause;
    QPushButton *mStop;
    QCheckBox *mStepMode;
    QPushButton *mApply;
    QLabel *mWaiting;
    QProgressBar *mProgress;
    QListWidget *mList;
};

} // namespace PzBridge

#endif // PZBRIDGEDOCK_H
