#include "pzbridgedock.h"

#include "pzbridgeserver.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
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
    mPause = new QPushButton(QStringLiteral("Pausar"), body);
    mPause->setCheckable(true);
    mPause->setToolTip(QStringLiteral("Segura a fila; o lote em andamento espera entre dois comandos"));
    mStop = new QPushButton(QStringLiteral("Parar"), body);
    mStop->setToolTip(QStringLiteral("Cancela o lote em andamento (desfeito) e descarta a fila"));
    QPushButton *clear = new QPushButton(QStringLiteral("Limpar"), body);
    top->addWidget(mStatus, 1);
    top->addWidget(mPause);
    top->addWidget(mStop);
    top->addWidget(clear);
    layout->addLayout(top);

    QHBoxLayout *step = new QHBoxLayout;
    mStepMode = new QCheckBox(QStringLiteral("Passo a passo"), body);
    mStepMode->setToolTip(QStringLiteral("Cada comando espera um clique em Aplicar"));
    mApply = new QPushButton(QStringLiteral("Aplicar"), body);
    mWaiting = new QLabel(body);
    step->addWidget(mStepMode);
    step->addWidget(mApply);
    step->addWidget(mWaiting, 1);
    layout->addLayout(step);

    mProgress = new QProgressBar(body);
    mProgress->setTextVisible(true);
    mProgress->setFormat(QStringLiteral("%v / %m"));
    mProgress->hide();
    layout->addWidget(mProgress);

    mList = new QListWidget(body);
    mList->setUniformItemSizes(true);
    layout->addWidget(mList, 1);
    setWidget(body);

    mStatus->setText(server->port()
                     ? QStringLiteral("127.0.0.1:%1").arg(server->port())
                     : QStringLiteral("desligado"));
    server->setControlArea(this);

    connect(mPause, &QPushButton::toggled, server, &Server::setPaused);
    connect(server, &Server::pausedChanged, this, [this](bool paused) {
        mPause->setChecked(paused);
        updateButtons();
    });
    connect(mStop, &QPushButton::clicked, this, [this]() {
        const int dropped = mServer->cancelAll();
        addLine(QStringLiteral("%1  Parar: lote cancelado, %2 pedido(s) descartado(s)")
                .arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss"))).arg(dropped), true);
    });
    connect(mStepMode, &QCheckBox::toggled, server, &Server::setStepMode);
    connect(server, &Server::stepModeChanged, this, [this](bool enabled) {
        mStepMode->setChecked(enabled);
        updateButtons();
    });
    connect(mApply, &QPushButton::clicked, server, &Server::approveStep);
    connect(server, &Server::stepWaiting, this, [this](const QString &method, const QString &label) {
        mWaiting->setText(method.isEmpty() ? QString() : QStringLiteral("Esperando: %1").arg(label));
        updateButtons();
    });
    connect(server, &Server::progress, this, [this](int done, int total) {
        mProgress->setMaximum(qMax(1, total));
        mProgress->setValue(done);
        mProgress->setVisible(done < total);
    });
    connect(clear, &QPushButton::clicked, mList, &QListWidget::clear);
    connect(server, &Server::commandStarted, this, [this](const QString &method, const QString &label) {
        Q_UNUSED(method)
        mStatus->setText(QStringLiteral("Executando: %1").arg(label));
    });
    connect(server, &Server::commandFinished, this,
            [this](const QString &method, bool ok, const QString &message, int ms) {
        mStatus->setText(QStringLiteral("127.0.0.1:%1").arg(mServer->port()));
        mProgress->hide();
        if (method == QLatin1String("app.ping"))
            return;
        QString text = QStringLiteral("%1  %2  %3 ms").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), method).arg(ms);
        if (!ok)
            text += QStringLiteral("  ERRO: ") + message;
        addLine(text, !ok);
    });
    updateButtons();
}

void Dock::updateButtons()
{
    mPause->setText(mServer->isPaused() ? QStringLiteral("Continuar") : QStringLiteral("Pausar"));
    mApply->setEnabled(mServer->isWaitingForStep());
    mApply->setVisible(mServer->isStepMode());
    mWaiting->setVisible(mServer->isStepMode());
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
