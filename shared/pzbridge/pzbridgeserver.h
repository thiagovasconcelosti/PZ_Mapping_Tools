#ifndef PZBRIDGESERVER_H
#define PZBRIDGESERVER_H

#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>

class QTcpServer;
class QTcpSocket;
class QTimer;
#include <QUndoStack>
#include <QWidget>

namespace PzBridge {

static const char *const ProtocolVersion = "0.1";

enum ErrorCode {
    ParseError = -32700,
    InvalidRequest = -32600,
    MethodNotFound = -32601,
    InvalidParams = -32602,
    Unauthorized = -32000,
    NoDocument = -32001,
    NotFound = -32002,
    OutOfBounds = -32003,
    Busy = -32004,
    ScriptError = -32005,
    Paused = -32006,
    InternalError = -32010
};

struct Error
{
    Error(int code, const QString &message, const QJsonValue &data = QJsonValue())
        : code(code), message(message), data(data) {}
    int code;
    QString message;
    QJsonValue data;
};

struct Context
{
    bool dryRun = false;
    QString label;
    QString method;
};

typedef std::function<QJsonValue(const QJsonObject &params, Context &ctx)> Handler;

struct Method
{
    QString name;
    QString description;
    QJsonObject params;
    QJsonObject result;
    bool mutates = false;
    Handler handler;
};

// Small helpers for handlers.
int intParam(const QJsonObject &p, const char *key);
int intParam(const QJsonObject &p, const char *key, int defaultValue);
QString stringParam(const QJsonObject &p, const char *key);
QString stringParam(const QJsonObject &p, const char *key, const QString &defaultValue);
bool boolParam(const QJsonObject &p, const char *key, bool defaultValue);
QJsonObject schemaObject(const QJsonObject &properties, const QStringList &required = QStringList());
QJsonObject schemaType(const char *type, const QString &description = QString());

class Server : public QObject
{
    Q_OBJECT

public:
    Server(const QString &editor, quint16 defaultPort, QObject *parent = nullptr);
    ~Server() override;

    void setVersion(const QString &version) { mVersion = version; }
    void setMainWindow(QWidget *window) { mMainWindow = window; }
    QWidget *mainWindow() const { return mMainWindow; }
    void setUndoStackProvider(std::function<QUndoStack*()> provider) { mUndoStackProvider = provider; }
    void setCaptureProvider(std::function<QImage(const QJsonObject &params)> provider) { mCaptureProvider = provider; }
    void setInfoProvider(std::function<QJsonObject()> provider) { mInfoProvider = provider; }

    void addMethod(const Method &method);
    void addMethod(const QString &name, const QString &description, bool mutates,
                   const QJsonObject &params, Handler handler);

    bool start();
    quint16 port() const { return mPort; }
    QString editor() const { return mEditor; }

    // Runs one call the same way a client request does (undo macro, dryRun, capture).
    QJsonValue call(const QString &method, const QJsonObject &params);

    bool isPaused() const { return mPaused; }
    void setPaused(bool paused);
    bool isExecuting() const { return mDepth > 0; }

    QUndoStack *undoStack() const;
    QImage capture(const QJsonObject &params) const;

    void emitEvent(const QString &type, const QJsonObject &data = QJsonObject());

    static QString configDirectory();

signals:
    void commandStarted(const QString &method, const QString &label);
    void commandFinished(const QString &method, bool ok, const QString &message, int elapsedMs);
    void pausedChanged(bool paused);

private:
    struct Client
    {
        QPointer<QTcpSocket> socket;
        bool authenticated = false;
        QSet<QString> eventTypes;
        bool subscribed = false;
        QByteArray buffer;
    };

    struct Pending
    {
        QPointer<QTcpSocket> socket;
        QString inboxFile;
        QJsonValue message;
    };

    void registerCoreMethods();
    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void onDisconnected(QTcpSocket *socket);
    void enqueue(const Pending &pending);
    void processQueue();
    QJsonObject handleMessage(const QJsonValue &message, Client *client);
    QJsonValue dispatch(const QString &method, const QJsonObject &params, bool topLevel);
    void send(QTcpSocket *socket, const QJsonObject &message);
    void ensureUndoStackConnected();
    void writeDiscoveryFile();
    void removeDiscoveryFile();
    void loadToken();
    void pollInbox();
    void finishInboxRequest(const QString &file, const QJsonValue &response);
    QJsonValue actionList() const;
    QJsonValue actionTrigger(const QJsonObject &params);

    QString mEditor;
    QString mVersion;
    quint16 mDefaultPort;
    quint16 mPort = 0;
    QString mToken;
    QTcpServer *mServer = nullptr;
    QHash<QTcpSocket*, Client> mClients;
    QList<Pending> mQueue;
    bool mProcessing = false;
    int mDepth = 0;
    bool mUserMacroOpen = false;
    bool mPaused = false;
    QPointer<QWidget> mMainWindow;
    QPointer<QUndoStack> mConnectedStack;
    std::function<QUndoStack*()> mUndoStackProvider;
    std::function<QImage(const QJsonObject &)> mCaptureProvider;
    std::function<QJsonObject()> mInfoProvider;
    QHash<QString, Method> mMethods;
    QStringList mMethodOrder;
    QString mInboxRoot;
    QTimer *mInboxTimer = nullptr;
    QSet<QString> mInboxInFlight;
};

} // namespace PzBridge

#endif // PZBRIDGESERVER_H
