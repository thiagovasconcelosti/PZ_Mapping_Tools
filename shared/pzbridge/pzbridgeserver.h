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
#include <QRect>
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

static const char *const ProtocolVersion = "0.2";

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
    Cancelled = -32007,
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
    // Area the handler changed (tile coordinates). Optional: when left
    // empty the server infers it from the params (x/y/w/h, rects, points...).
    QRect changed;
    int changedLevel = 0;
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
    // Registers a copy of an existing method under another name
    // (does nothing when the target is not registered).
    void addAlias(const QString &alias, const QString &target);

    bool start();
    // Stops listening and polling the inbox so a new instance can take over
    // the port right away (app.restart).
    void shutdownForRestart();
    // Starts a new instance of this executable with the same token and inbox,
    // after freeing the port. Returns false (and keeps serving) on failure.
    bool startReplacement(const QStringList &arguments);
    // Closes the main window the normal way (settings written, documents
    // closed, "closed cleanly" recorded). force skips the window's close
    // checks, so unsaved changes are lost. Returns false if the window
    // refused to close.
    bool closeMainWindow(bool force);
    // Documents with unsaved changes, from doc.list (empty when unknown).
    QStringList modifiedDocuments();
    quint16 port() const { return mPort; }
    QString token() const { return mToken; }
    QString tokenFile() const { return mTokenFile; }
    QString inboxRoot() const { return mInboxRoot; }
    QJsonObject bridgeStatus() const;
    QString editor() const { return mEditor; }

    // Runs one call the same way a client request does (undo macro, dryRun, capture).
    QJsonValue call(const QString &method, const QJsonObject &params);

    bool isPaused() const { return mPaused; }
    void setPaused(bool paused);
    bool isExecuting() const { return mDepth > 0; }

    // Step mode: every command waits for approveStep() (Apply in the dock,
    // or queue.step). Off by default; when off nothing ever waits.
    bool isStepMode() const { return mStepMode; }
    void setStepMode(bool enabled);
    bool isWaitingForStep() const { return mWaitingStep; }
    QString waitingStepText() const { return mWaitingText; }
    void approveStep();
    // Stops the running batch between two items (it answers Cancelled and is
    // undone) and drops the queued requests. Returns how many were dropped.
    int cancelAll();
    int queuedCount() const { return mQueue.size(); }
    // Widget that keeps receiving clicks while a batch pumps events (the dock).
    void setControlArea(QWidget *widget) { mControlArea = widget; }

    // Handlers may report the area they changed (in addition to Context::changed).
    void noteEdited(const QRect &rect, int level = 0);
    QRect lastEditedRect() const { return mLastEdited; }
    int lastEditedLevel() const { return mLastEditedLevel; }

    bool hasMethod(const QString &name) const { return mMethods.contains(name); }
    // Checks a call against the method's schema without running it.
    QJsonArray validateParams(const QString &method, const QJsonObject &params,
                              QJsonArray *warnings = nullptr) const;
    QStringList suggestMethods(const QString &name) const;

    // Documents and camera kept across app.restart. Without handlers the
    // server uses doc.list / doc.open / view.get / view.center / view.zoom.
    void setSessionHandlers(std::function<QJsonObject()> save,
                            std::function<void(const QJsonObject &)> restore)
    { mSessionSave = save; mSessionRestore = restore; }
    bool saveSession();
    static QString sessionFilePath(const QString &editor);

    QUndoStack *undoStack() const;
    QImage capture(const QJsonObject &params) const;

    void emitEvent(const QString &type, const QJsonObject &data = QJsonObject());

    static QString configDirectory();

signals:
    void commandStarted(const QString &method, const QString &label);
    void commandFinished(const QString &method, bool ok, const QString &message, int elapsedMs);
    void pausedChanged(bool paused);
    void stepModeChanged(bool enabled);
    // Empty method: nothing is waiting any more.
    void stepWaiting(const QString &method, const QString &label);
    void progress(int done, int total);
    void edited(const QRect &rect, int level);
    void cancelled();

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
        qint64 queuedAt = 0;
    };

    void registerCoreMethods();
    void onNewConnection();
    void onReadyRead(QTcpSocket *socket);
    void onDisconnected(QTcpSocket *socket);
    void enqueue(const Pending &pending);
    void processQueue();
    bool isImmediate(const QString &method) const;
    void respondError(const Pending &pending, int code, const QString &message,
                      const QJsonValue &data = QJsonValue());
    void pumpEvents();
    void waitForStep(const QString &method, const QString &label);
    void waitWhilePaused();
    void throwIfCancelled(int done, int total);
    void emitProgress(int done, int total);
    void recordEdit(const QString &method, const QJsonObject &params,
                    const QJsonValue &result, const Context &ctx);
    void finishEdits(const QString &method);
    QJsonValue runBatch(const QJsonObject &params, Context &ctx);
    QJsonObject defaultSessionSave();
    void defaultSessionRestore(const QJsonObject &session);
    void restoreSession();
    QJsonObject handleMessage(const QJsonValue &message, Client *client);
    QJsonValue dispatch(const QString &method, const QJsonObject &params, bool topLevel);
    void send(QTcpSocket *socket, const QJsonObject &message);
    void ensureUndoStackConnected();
    void writeDiscoveryFile();
    void removeDiscoveryFile();
    void loadToken();
    void loadInbox();
    bool tryListen();
    static QJsonObject readConfig();
    static bool writeConfig(const QJsonObject &changes);
    void pollInbox();
    void finishInboxRequest(const QString &file, const QJsonValue &response);
    QJsonValue actionList() const;
    QJsonValue actionTrigger(const QJsonObject &params);

    QString mEditor;
    QString mVersion;
    quint16 mDefaultPort;
    quint16 mPort = 0;
    QString mToken;
    QString mTokenFile;
    QString mTokenSource;
    quint16 mListenPort = 0;
    int mListenAttempts = 0;
    bool mShuttingDown = false;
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

    bool mStepMode = false;
    bool mWaitingStep = false;
    bool mStepApproved = false;
    QString mWaitingText;
    bool mCancelRequested = false;
    QPointer<QWidget> mControlArea;
    QJsonValue mCurrentId;
    QPointer<QTcpSocket> mCurrentSocket;
    bool mCurrentWantsProgress = false;
    QRect mEditRect;
    int mEditLevel = 0;
    QRect mLastEdited;
    int mLastEditedLevel = 0;
    QJsonObject mResponseEdited;
    std::function<QJsonObject()> mSessionSave;
    std::function<void(const QJsonObject &)> mSessionRestore;
    QJsonObject mPendingSession;
};

} // namespace PzBridge

#endif // PZBRIDGESERVER_H
