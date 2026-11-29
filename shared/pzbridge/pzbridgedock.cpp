#include "pzbridgedock.h"

#include "pzbridgeserver.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTime>
#include <QVBoxLayout>

namespace PzBridge {

Dock::Dock(Server *server, QWidget *parent)
    : QDockWidget(QStringLiteral("API"), parent)
    , mServer(server)
{
    setObjectName(QStringLiteral("PzBridgeDock"));
    QWidget *body = new QWidget(this);
    QVBoxLayout *layout = new QVBoxLayout(body);
    layout->setContentsMargins(4, 4, 4, 4);

    QHBoxLayout *top = new QHBoxLayout;
    mStatus = new QLabel(body);
    mPause = new QCheckBox(QStringLiteral("Pausar"), body);
    QPushButton *clear = new QPushButton(QStringLiteral("Limpar"), body);
    top->addWidget(mStatus, 1);
    top->addWidget(mPause);
    top->addWidget(clear);
    layout->addLayout(top);

    mList = new QListWidget(body);
    mList->setUniformItemSizes(true);
    layout->addWidget(mList, 1);
    setWidget(body);

    mStatus->setText(server->port()
                     ? QStringLiteral("127.0.0.1:%1").arg(server->port())
                     : QStringLiteral("desligado"));

    connect(mPause, &QCheckBox::toggled, server, &Server::setPaused);
    connect(server, &Server::pausedChanged, mPause, &QCheckBox::setChecked);
    connect(clear, &QPushButton::clicked, mList, &QListWidget::clear);
    connect(server, &Server::commandStarted, this, [this](const QString &method, const QString &label) {
        Q_UNUSED(method)
        mStatus->setText(QStringLiteral("Executando: %1").arg(label));
    });
    connect(server, &Server::commandFinished, this,
            [this](const QString &method, bool ok, const QString &message, int ms) {
        mStatus->setText(QStringLiteral("127.0.0.1:%1").arg(mServer->port()));
        if (method == QLatin1String("app.ping"))
            return;
        QString text = QStringLiteral("%1  %2  %3 ms").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), method).arg(ms);
        if (!ok)
            text += QStringLiteral("  ERRO: ") + message;
        addLine(text, !ok);
    });
}

void Dock::addLine(const QString &text, bool error)
{
    QListWidgetItem *item = new QListWidgetItem(text);
    if (error)
        item->setForeground(Qt::red);
    mList->addItem(item);
    while (mList->count() > 500)
        delete mList->takeItem(0);
    mList->scrollToBottom();
}

} // namespace PzBridge
