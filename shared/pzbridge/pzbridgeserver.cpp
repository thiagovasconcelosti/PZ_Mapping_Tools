#include "pzbridgeserver.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUndoStack>
#include <QVector>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <memory>

namespace PzBridge {

static const int MaxLineBytes = 64 * 1024 * 1024;
static const qint64 BusyAfterMs = 5000;
static const qint64 SessionMaxAgeMs = 10 * 60 * 1000;

static QString L(const char *s) { return QString::fromLatin1(s); }

int intParam(const QJsonObject &p, const char *key)
{
    const QJsonValue v = p.value(L(key));
    if (!v.isDouble())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be an integer").arg(L(key)));
    return v.toInt();
}

int intParam(const QJsonObject &p, const char *key, int defaultValue)
{
    const QJsonValue v = p.value(L(key));
    if (v.isUndefined() || v.isNull())
        return defaultValue;
    if (!v.isDouble())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be an integer").arg(L(key)));
    return v.toInt();
}

QString stringParam(const QJsonObject &p, const char *key)
{
    const QJsonValue v = p.value(L(key));
    if (!v.isString())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be a string").arg(L(key)));
    return v.toString();
}

QString stringParam(const QJsonObject &p, const char *key, const QString &defaultValue)
{
    const QJsonValue v = p.value(L(key));
    if (v.isUndefined() || v.isNull())
        return defaultValue;
    if (!v.isString())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be a string").arg(L(key)));
    return v.toString();
}

bool boolParam(const QJsonObject &p, const char *key, bool defaultValue)
{
    const QJsonValue v = p.value(L(key));
    if (v.isUndefined() || v.isNull())
        return defaultValue;
    if (!v.isBool())
        throw Error(InvalidParams, QStringLiteral("Parameter '%1' must be a boolean").arg(L(key)));
    return v.toBool();
}

QJsonObject schemaObject(const QJsonObject &properties, const QStringList &required)
{
    QJsonObject o;
    o.insert(L("type"), L("object"));
    o.insert(L("properties"), properties);
    if (!required.isEmpty())
        o.insert(L("required"), QJsonArray::fromStringList(required));
    return o;
}

QJsonObject schemaType(const char *type, const QString &description)
{
    QJsonObject o;
    o.insert(L("type"), L(type));
    if (!description.isEmpty())
        o.insert(L("description"), description);
    return o;
}

static QJsonObject errorObject(const QJsonValue &id, int code, const QString &message,
                               const QJsonValue &data = QJsonValue())
{
    QJsonObject err;
    err.insert(L("code"), code);
    err.insert(L("message"), message);
    if (!data.isUndefined() && !data.isNull())
        err.insert(L("data"), data);
    QJsonObject o;
    o.insert(L("jsonrpc"), L("2.0"));
    o.insert(L("id"), id.isUndefined() ? QJsonValue() : id);
    o.insert(L("error"), err);
    return o;
}

static QJsonObject resultObject(const QJsonValue &id, const QJsonValue &result)
{
    QJsonObject o;
    o.insert(L("jsonrpc"), L("2.0"));
    o.insert(L("id"), id);
    o.insert(L("result"), result);
    return o;
}

// Removes the redo entries above the current index (QUndoStack has no API
// for it): pushing an obsolete command truncates the redo list and is then
// discarded by the stack itself.
static void dropRedoEntries(QUndoStack *stack)
{
    if (!stack || !stack->canRedo())
        return;
    QUndoCommand *marker = new QUndoCommand;
    marker->setObsolete(true);
    stack->push(marker);
}

static QString pngBase64(const QImage &image)
{
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return QString::fromLatin1(bytes.toBase64());
}

static QJsonObject retryData(bool retryable, const char *reason = nullptr)
{
    QJsonObject o;
    o.insert(L("retryable"), retryable);
    if (reason)
        o.insert(L("reason"), L(reason));
    return o;
}

static int editDistance(const QString &a, const QString &b)
{
    const QString x = a.toLower(), y = b.toLower();
    QVector<int> prev(y.size() + 1), cur(y.size() + 1);
    for (int j = 0; j <= y.size(); ++j)
        prev[j] = j;
    for (int i = 1; i <= x.size(); ++i) {
        cur[0] = i;
        for (int j = 1; j <= y.size(); ++j) {
            const int cost = x.at(i - 1) == y.at(j - 1) ? 0 : 1;
            cur[j] = qMin(qMin(prev[j] + 1, cur[j - 1] + 1), prev[j - 1] + cost);
        }
        prev.swap(cur);
    }
    return prev[y.size()];
}

static QStringList closestNames(const QString &name, const QStringList &candidates, int max = 3)
{
    if (name.isEmpty())
        return QStringList();
    const QString tail = name.section(QLatin1Char('.'), -1).toLower();
    const int limit = qMax(2, name.size() / 3);
    QList<QPair<int, QString>> scored;
    for (const QString &c : candidates) {
        int d = editDistance(name, c);
        if (d > limit) {
            const QString cTail = c.section(QLatin1Char('.'), -1).toLower();
            if (cTail == tail || c.contains(name, Qt::CaseInsensitive))
                d = limit;
            else
                continue;
        }
        scored.append(qMakePair(d, c));
    }
    std::sort(scored.begin(), scored.end());
    QStringList out;
    for (const auto &p : scored) {
        if (out.size() >= max)
            break;
        out << p.second;
    }
    return out;
}

static QString jsonTypeName(const QJsonValue &v)
{
    switch (v.type()) {
    case QJsonValue::Null: return L("null");
    case QJsonValue::Bool: return L("boolean");
    case QJsonValue::Double:
        return v.toDouble() == std::floor(v.toDouble()) ? L("integer") : L("number");
    case QJsonValue::String: return L("string");
    case QJsonValue::Array: return L("array");
    case QJsonValue::Object: return L("object");
    default: return L("undefined");
    }
}

static bool typeMatches(const QString &type, const QJsonValue &v)
{
    if (type == QLatin1String("integer"))
        return v.isDouble() && v.toDouble() == std::floor(v.toDouble());
    if (type == QLatin1String("number"))
        return v.isDouble();
    if (type == QLatin1String("string"))
        return v.isString();
    if (type == QLatin1String("boolean"))
        return v.isBool();
    if (type == QLatin1String("array"))
        return v.isArray();
    if (type == QLatin1String("object"))
        return v.isObject();
    if (type == QLatin1String("null"))
        return v.isNull();
    return true;
}

static bool schemaAccepts(const QJsonObject &schema, const QJsonValue &v, QString *expected)
{
    const QJsonValue t = schema.value(L("type"));
    QStringList types;
    if (t.isString())
        types << t.toString();
    else if (t.isArray())
        for (const QJsonValue &x : t.toArray())
            types << x.toString();
    if (types.isEmpty())
        return true;
    for (const QString &type : types)
        if (typeMatches(type, v))
            return true;
    if (expected)
        *expected = types.join(QLatin1Char('|'));
    return false;
}

static bool intAt(const QJsonObject &o, const char *key, int *out)
{
    const QJsonValue v = o.value(L(key));
    if (!v.isDouble())
        return false;
    *out = int(std::floor(v.toDouble()));
    return true;
}

static QRect rectFromValue(const QJsonValue &v)
{
    if (v.isObject()) {
        const QJsonObject o = v.toObject();
        int x, y, w = 1, h = 1;
        if (!intAt(o, "x", &x) || !intAt(o, "y", &y))
            return QRect();
        if (!intAt(o, "w", &w))
            intAt(o, "width", &w);
        if (!intAt(o, "h", &h))
            intAt(o, "height", &h);
        return QRect(x, y, qMax(1, w), qMax(1, h));
    }
    if (v.isArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() < 2 || !a.at(0).isDouble() || !a.at(1).isDouble())
            return QRect();
        const int x = a.at(0).toInt(), y = a.at(1).toInt();
        if (a.size() >= 4 && a.at(2).isDouble() && a.at(3).isDouble())
            return QRect(x, y, qMax(1, a.at(2).toInt()), qMax(1, a.at(3).toInt()));
        return QRect(x, y, 1, 1);
    }
    return QRect();
}

static QRect uniteList(const QJsonValue &v)
{
    QRect r;
    if (!v.isArray())
        return r;
    for (const QJsonValue &e : v.toArray()) {
        const QRect one = rectFromValue(e);
        if (one.isValid())
            r = r.isValid() ? r.united(one) : one;
    }
    return r;
}

static QRect inferEditRect(const QJsonObject &params, const QJsonValue &result)
{
    const QJsonObject res = result.toObject();
    for (const char *key : {"changed", "bounds"}) {
        const QRect r = rectFromValue(res.value(L(key)));
        if (r.isValid())
            return r;
    }
    int x1, y1, x2, y2;
    if (intAt(params, "x1", &x1) && intAt(params, "y1", &y1) && intAt(params, "x2", &x2) && intAt(params, "y2", &y2))
        return QRect(QPoint(qMin(x1, x2), qMin(y1, y2)), QPoint(qMax(x1, x2), qMax(y1, y2)));
    int x, y;
    if (intAt(params, "x", &x) && intAt(params, "y", &y)) {
        int w = 0, h = 0;
        if (!intAt(params, "w", &w))
            intAt(res, "width", &w);
        if (!intAt(params, "h", &h))
            intAt(res, "height", &h);
        const QJsonValue rows = params.value(L("rows"));
        if (rows.isArray() && w <= 0 && h <= 0) {
            h = rows.toArray().size();
            for (const QJsonValue &row : rows.toArray())
                w = qMax(w, row.isString() ? row.toString().size() : row.toArray().size());
        }
        return QRect(x, y, qMax(1, w), qMax(1, h));
    }
    for (const char *key : {"rect", "region"}) {
        const QRect r = rectFromValue(params.value(L(key)));
        if (r.isValid())
            return r;
    }
    for (const char *key : {"rects", "points", "path", "cells", "polygon", "tiles"}) {
        const QRect r = uniteList(params.value(L(key)));
        if (r.isValid())
            return r;
    }
    return QRect();
}

static int inferEditLevel(const QJsonObject &params)
{
    int level;
    if (intAt(params, "level", &level))
        return level;
    const QString layer = params.value(L("layer")).toString();
    const int underscore = layer.indexOf(QLatin1Char('_'));
    if (underscore > 0) {
        bool ok = false;
        const int n = layer.left(underscore).toInt(&ok);
        if (ok)
            return n;
    }
    return 0;
}

static QJsonObject rectJson(const QRect &r)
{
    QJsonObject o;
    o.insert(L("x"), r.x());
    o.insert(L("y"), r.y());
    o.insert(L("w"), r.width());
    o.insert(L("h"), r.height());
    return o;
}

// While a batch pumps events, user input only reaches the control area (the
// API dock), so nothing typed or clicked on the map lands inside the batch.
class InputGate : public QObject
{
public:
    explicit InputGate(QWidget *allowed) : mAllowed(allowed) { qApp->installEventFilter(this); }
    ~InputGate() override { qApp->removeEventFilter(this); }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
        case QEvent::Wheel:
        case QEvent::ContextMenu:
        case QEvent::Drop:
        case QEvent::TabletPress: {
            QWidget *w = qobject_cast<QWidget*>(object);
            if (!w)
                return false;
            return !allowed(w);
        }
        case QEvent::Shortcut:
        case QEvent::ShortcutOverride: {
            QWidget *w = qobject_cast<QWidget*>(object);
            return !(w && allowed(w));
        }
        default:
            return false;
        }
    }

private:
    bool allowed(QWidget *w) const
    {
        return mAllowed && (w == mAllowed.data() || mAllowed->isAncestorOf(w));
    }
    QPointer<QWidget> mAllowed;
};

Server::Server(const QString &editor, quint16 defaultPort, QObject *parent)
    : QObject(parent)
    , mEditor(editor)
    , mDefaultPort(defaultPort)
{
    registerCoreMethods();
}

Server::~Server()
{
    removeDiscoveryFile();
}

QString Server::configDirectory()
{
    QString base = qEnvironmentVariable("APPDATA");
    if (base.isEmpty())
        base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    return QDir(base).absoluteFilePath(QStringLiteral("pzbridge"));
}

void Server::addMethod(const Method &method)
{
    if (!mMethods.contains(method.name))
        mMethodOrder.append(method.name);
    mMethods.insert(method.name, method);
}

void Server::addMethod(const QString &name, const QString &description, bool mutates,
                       const QJsonObject &params, Handler handler)
{
    Method m;
    m.name = name;
    m.description = description;
    m.mutates = mutates;
    m.params = params.isEmpty() ? schemaObject(QJsonObject()) : params;
    m.handler = handler;
    addMethod(m);
}

void Server::addAlias(const QString &alias, const QString &target)
{
    auto it = mMethods.constFind(target);
    if (it == mMethods.constEnd() || alias == target)
        return;
    Method m = it.value();
    m.name = alias;
    m.description = QStringLiteral("Same as %1.").arg(target);
    addMethod(m);
}

QJsonObject Server::readConfig()
{
    QFile config(QDir(configDirectory()).absoluteFilePath(QStringLiteral("config.json")));
    if (!config.open(QIODevice::ReadOnly))
        return QJsonObject();
    return QJsonDocument::fromJson(config.readAll()).object();
}

bool Server::writeConfig(const QJsonObject &changes)
{
    QJsonObject o = readConfig();
    bool changed = false;
    for (auto it = changes.constBegin(); it != changes.constEnd(); ++it) {
        if (it.value().isNull() || (it.value().isString() && it.value().toString().isEmpty())) {
            if (o.contains(it.key())) {
                o.remove(it.key());
                changed = true;
            }
        } else if (o.value(it.key()) != it.value()) {
            o.insert(it.key(), it.value());
            changed = true;
        }
    }
    if (!changed)
        return true;
    QDir().mkpath(configDirectory());
    QSaveFile file(QDir(configDirectory()).absoluteFilePath(QStringLiteral("config.json")));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return file.commit();
}

static QString readTokenFile(const QString &path)
{
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(file.readAll()).trimmed();
}

// Token order: PZBRIDGE_TOKEN, PZBRIDGE_TOKEN_FILE, config.json "tokenFile",
// config.json "token", then <config dir>/token (created when missing).
// What came from the environment is remembered in config.json, so the next
// start (app.restart, a double click, a shortcut) gets the same token and
// inbox without the environment. PZBRIDGE_NO_REMEMBER=1 turns that off.
void Server::loadToken()
{
    const QJsonObject config = readConfig();
    const bool remember = qEnvironmentVariable("PZBRIDGE_NO_REMEMBER") != QLatin1String("1");
    const QString envToken = qEnvironmentVariable("PZBRIDGE_TOKEN").trimmed();
    const QString envTokenFile = qEnvironmentVariable("PZBRIDGE_TOKEN_FILE").trimmed();
    mTokenFile.clear();
    mTokenSource.clear();

    if (!envToken.isEmpty()) {
        mToken = envToken;
        mTokenSource = QStringLiteral("env");
        if (!envTokenFile.isEmpty() && readTokenFile(envTokenFile) == envToken)
            mTokenFile = envTokenFile;
        if (remember) {
            QJsonObject changes;
            if (!mTokenFile.isEmpty()) {
                changes.insert(L("tokenFile"), QDir::toNativeSeparators(mTokenFile));
                changes.insert(L("token"), QJsonValue::Null);
            } else {
                changes.insert(L("token"), mToken);
                changes.insert(L("tokenFile"), QJsonValue::Null);
            }
            writeConfig(changes);
        }
        return;
    }
    if (!envTokenFile.isEmpty()) {
        mToken = readTokenFile(envTokenFile);
        if (!mToken.isEmpty()) {
            mTokenFile = envTokenFile;
            mTokenSource = QStringLiteral("env-file");
            if (remember) {
                QJsonObject changes;
                changes.insert(L("tokenFile"), QDir::toNativeSeparators(mTokenFile));
                changes.insert(L("token"), QJsonValue::Null);
                writeConfig(changes);
            }
            return;
        }
        qWarning().noquote() << "pzbridge: PZBRIDGE_TOKEN_FILE is empty or unreadable:" << envTokenFile;
    }
    const QString configTokenFile = config.value(L("tokenFile")).toString();
    if (!configTokenFile.isEmpty()) {
        mToken = readTokenFile(configTokenFile);
        if (!mToken.isEmpty()) {
            mTokenFile = configTokenFile;
            mTokenSource = QStringLiteral("config-file");
            return;
        }
        qWarning().noquote() << "pzbridge: tokenFile in config.json is empty or unreadable:" << configTokenFile;
    }
    mToken = config.value(L("token")).toString().trimmed();
    if (!mToken.isEmpty()) {
        mTokenSource = QStringLiteral("config");
        return;
    }

    QDir().mkpath(configDirectory());
    const QString defaultFile = QDir(configDirectory()).absoluteFilePath(QStringLiteral("token"));
    mToken = readTokenFile(defaultFile);
    if (mToken.isEmpty()) {
        QString token;
        for (int i = 0; i < 4; ++i)
            token += QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16, QLatin1Char('0'));
        mToken = token;
        QFile file(defaultFile);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            file.write(mToken.toUtf8());
            file.close();
        }
    }
    mTokenFile = defaultFile;
    mTokenSource = QStringLiteral("default");
}

void Server::loadInbox()
{
    const bool remember = qEnvironmentVariable("PZBRIDGE_NO_REMEMBER") != QLatin1String("1");
    mInboxRoot = qEnvironmentVariable("PZBRIDGE_INBOX").trimmed();
    if (!mInboxRoot.isEmpty()) {
        if (remember) {
            QJsonObject changes;
            changes.insert(L("inboxRoot"), QDir::toNativeSeparators(mInboxRoot));
            writeConfig(changes);
        }
    } else {
        mInboxRoot = readConfig().value(L("inboxRoot")).toString();
    }
    if (mInboxRoot.isEmpty()) {
        if (mInboxTimer)
            mInboxTimer->stop();
        return;
    }
    QDir().mkpath(QDir(mInboxRoot).absoluteFilePath(mEditor + QStringLiteral("/done")));
    if (!mInboxTimer) {
        mInboxTimer = new QTimer(this);
        mInboxTimer->setInterval(500);
        connect(mInboxTimer, &QTimer::timeout, this, &Server::pollInbox);
    }
    mInboxTimer->start();
    qInfo().noquote() << "pzbridge: inbox" << mInboxRoot;
}

bool Server::tryListen()
{
    if (!mServer) {
        mServer = new QTcpServer(this);
        connect(mServer, &QTcpServer::newConnection, this, &Server::onNewConnection);
    }
    if (mServer->isListening())
        return true;
    if (!mServer->listen(QHostAddress::LocalHost, mListenPort)) {
        if (mListenAttempts == 0)
            qWarning().noquote() << "pzbridge: could not listen on 127.0.0.1:" << mListenPort
                                 << mServer->errorString() << "(retrying; the inbox keeps working)";
        ++mListenAttempts;
        // An editor that is closing (app.restart) still holds the port for a
        // moment: retry every second for a minute, then every 10 seconds.
        QTimer::singleShot(mListenAttempts < 60 ? 1000 : 10000, this, [this]() {
            if (!mShuttingDown)
                tryListen();
        });
        return false;
    }
    mPort = mServer->serverPort();
    writeDiscoveryFile();
    qInfo().noquote() << "pzbridge:" << mEditor << "listening on 127.0.0.1:" << mPort
                      << (mListenAttempts ? QStringLiteral("after %1 retries").arg(mListenAttempts) : QString());
    mListenAttempts = 0;
    return true;
}

void Server::shutdownForRestart()
{
    mShuttingDown = true;
    if (mInboxTimer)
        mInboxTimer->stop();
    removeDiscoveryFile();
    if (mServer)
        mServer->close();
}

QStringList Server::modifiedDocuments()
{
    QStringList dirty;
    auto it = mMethods.constFind(QStringLiteral("doc.list"));
    if (it == mMethods.constEnd())
        return dirty;
    try {
        Context ctx;
        ctx.method = it->name;
        const QJsonValue v = it->handler(QJsonObject(), ctx);
        QJsonArray docs = v.toObject().value(L("docs")).toArray();
        if (docs.isEmpty())
            docs = v.toObject().value(L("documents")).toArray();
        if (docs.isEmpty() && v.isArray())
            docs = v.toArray();
        for (const QJsonValue &d : docs) {
            const QJsonObject o = d.toObject();
            if (o.value(L("modified")).toBool())
                dirty += o.value(L("path")).toString(o.value(L("file")).toString(o.value(L("name")).toString()));
        }
    } catch (...) {
    }
    QUndoStack *stack = undoStack();
    if (dirty.isEmpty() && stack && !stack->isClean())
        dirty += QStringLiteral("(active document)");
    return dirty;
}

bool Server::closeMainWindow(bool force)
{
    QWidget *window = mMainWindow.data();
    if (window && !force) {
        window->close();
        if (window->isVisible())
            return false;
    }
    return true;
}

bool Server::startReplacement(const QStringList &arguments)
{
    shutdownForRestart();
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    if (!mTokenFile.isEmpty()) {
        env.insert(QStringLiteral("PZBRIDGE_TOKEN_FILE"), mTokenFile);
        env.remove(QStringLiteral("PZBRIDGE_TOKEN"));
    } else if (!mToken.isEmpty()) {
        env.insert(QStringLiteral("PZBRIDGE_TOKEN"), mToken);
    }
    if (!mInboxRoot.isEmpty())
        env.insert(QStringLiteral("PZBRIDGE_INBOX"), mInboxRoot);
    env.insert(QStringLiteral("PZBRIDGE_REPLACING"), QStringLiteral("1"));
    QProcess process;
    process.setProgram(QCoreApplication::applicationFilePath());
    process.setArguments(arguments);
    process.setProcessEnvironment(env);
    process.setWorkingDirectory(QDir::currentPath());
    if (process.startDetached())
        return true;
    qWarning().noquote() << "pzbridge: could not start a new instance, keeping this one";
    mShuttingDown = false;
    tryListen();
    if (mInboxTimer && !mInboxRoot.isEmpty())
        mInboxTimer->start();
    return false;
}

bool Server::start()
{
    if (qEnvironmentVariable("PZBRIDGE_DISABLE") == QLatin1String("1"))
        return false;
    loadToken();

    quint16 port = mDefaultPort;
    bool ok = false;
    quint16 envPort = qEnvironmentVariable((QByteArrayLiteral("PZBRIDGE_PORT_") + mEditor.toUpper().toLatin1()).constData()).toUShort(&ok);
    if (!ok || !envPort)
        envPort = qEnvironmentVariable("PZBRIDGE_PORT").toUShort(&ok);
    if (ok && envPort)
        port = envPort;
    mListenPort = port;

    // The inbox does not depend on the TCP port: start it even when the port
    // is still busy, so the API is never fully off after a restart.
    loadInbox();
    tryListen();

    if (qEnvironmentVariable("PZBRIDGE_NO_RESTORE") != QLatin1String("1")) {
        QFile session(sessionFilePath(mEditor));
        if (session.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(session.readAll()).object();
            session.close();
            QFile::remove(session.fileName());
            const qint64 age = QDateTime::currentMSecsSinceEpoch()
                    - qint64(o.value(L("savedAt")).toDouble());
            if (age >= 0 && age < SessionMaxAgeMs && o.value(L("session")).isObject()) {
                mPendingSession = o.value(L("session")).toObject();
                QTimer::singleShot(1500, this, &Server::restoreSession);
            }
        }
    }

    connect(qApp, &QCoreApplication::aboutToQuit, this, &Server::removeDiscoveryFile);
    QTimer *stackTimer = new QTimer(this);
    stackTimer->setInterval(500);
    connect(stackTimer, &QTimer::timeout, this, &Server::ensureUndoStackConnected);
    stackTimer->start();
    return true;
}

void Server::writeDiscoveryFile()
{
    QDir().mkpath(configDirectory());
    QSaveFile file(QDir(configDirectory()).absoluteFilePath(mEditor + QStringLiteral(".json")));
    if (!file.open(QIODevice::WriteOnly))
        return;
    QJsonObject o;
    o.insert(L("port"), int(mPort));
    o.insert(L("pid"), qint64(QCoreApplication::applicationPid()));
    o.insert(L("protocol"), L(ProtocolVersion));
    o.insert(L("editor"), mEditor);
    if (!mTokenFile.isEmpty())
        o.insert(L("tokenFile"), QDir::toNativeSeparators(mTokenFile));
    if (!mInboxRoot.isEmpty())
        o.insert(L("inbox"), QDir::toNativeSeparators(mInboxRoot));
    file.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
    file.commit();
}

void Server::removeDiscoveryFile()
{
    if (!mPort)
        return;
    const QString path = QDir(configDirectory()).absoluteFilePath(mEditor + QStringLiteral(".json"));
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        if (o.value(QStringLiteral("pid")).toVariant().toLongLong() == QCoreApplication::applicationPid())
            QFile::remove(path);
    }
}

void Server::setPaused(bool paused)
{
    if (mPaused == paused)
        return;
    mPaused = paused;
    emit pausedChanged(paused);
    if (!paused)
        QTimer::singleShot(0, this, &Server::processQueue);
}

void Server::setStepMode(bool enabled)
{
    if (mStepMode == enabled)
        return;
    mStepMode = enabled;
    emit stepModeChanged(enabled);
    QJsonObject o;
    o.insert(L("enabled"), enabled);
    emitEvent(QStringLiteral("step.mode"), o);
}

void Server::approveStep()
{
    if (mWaitingStep)
        mStepApproved = true;
}

int Server::cancelAll()
{
    const bool running = mDepth > 0 || mWaitingStep;
    if (running)
        mCancelRequested = true;
    const QList<Pending> queue = mQueue;
    mQueue.clear();
    for (const Pending &p : queue)
        respondError(p, Cancelled, QStringLiteral("Cancelled in the editor before it ran"), retryData(false, "cancelled"));
    QJsonObject o;
    o.insert(L("dropped"), queue.size());
    o.insert(L("running"), running);
    emitEvent(QStringLiteral("queue.cancelled"), o);
    emit cancelled();
    return queue.size();
}

void Server::respondError(const Pending &pending, int code, const QString &message, const QJsonValue &data)
{
    const QJsonObject o = pending.message.toObject();
    if (!pending.inboxFile.isEmpty()) {
        const QJsonValue id = o.contains(L("id")) ? o.value(L("id"))
                                                 : QJsonValue(QFileInfo(pending.inboxFile).completeBaseName());
        QJsonObject response = errorObject(id, code, message, data);
        response.insert(L("ms"), 0);
        finishInboxRequest(pending.inboxFile, response);
        return;
    }
    if (!pending.socket || !o.contains(L("id")))
        return;
    QJsonObject response = errorObject(o.value(L("id")), code, message, data);
    response.insert(L("ms"), 0);
    send(pending.socket, response);
}

bool Server::isImmediate(const QString &method) const
{
    return method == QLatin1String("app.ping") || method == QLatin1String("view.stepMode")
            || method.startsWith(QLatin1String("queue."));
}

void Server::pumpEvents()
{
    InputGate gate(mControlArea);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

void Server::throwIfCancelled(int done, int total)
{
    if (!mCancelRequested)
        return;
    QJsonObject data = retryData(false, "cancelled");
    data.insert(L("done"), done);
    data.insert(L("total"), total);
    throw Error(Cancelled, QStringLiteral("Cancelled in the editor after %1 of %2 commands (nothing was kept)")
                .arg(done).arg(total), data);
}

void Server::waitWhilePaused()
{
    if (!mPaused || mCancelRequested)
        return;
    emitEvent(QStringLiteral("queue.waiting"), QJsonObject());
    QTimer heartbeat;
    heartbeat.start(100);
    InputGate gate(mControlArea);
    while (mPaused && !mCancelRequested)
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
}

void Server::waitForStep(const QString &method, const QString &label)
{
    if (!mStepMode)
        return;
    mWaitingStep = true;
    mStepApproved = false;
    mWaitingText = label.isEmpty() ? method : label;
    emit stepWaiting(method, mWaitingText);
    QJsonObject ev;
    ev.insert(L("method"), method);
    ev.insert(L("label"), mWaitingText);
    emitEvent(QStringLiteral("step.waiting"), ev);
    {
        QTimer heartbeat;
        heartbeat.start(100);
        std::unique_ptr<InputGate> gate(mDepth > 0 ? new InputGate(mControlArea) : nullptr);
        while (mStepMode && !mStepApproved && !mCancelRequested)
            QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents);
    }
    mWaitingStep = false;
    mStepApproved = false;
    mWaitingText.clear();
    emit stepWaiting(QString(), QString());
    if (mCancelRequested)
        throw Error(Cancelled, QStringLiteral("Cancelled in the editor before %1 ran").arg(method),
                    retryData(false, "cancelled"));
}

void Server::emitProgress(int done, int total)
{
    emit progress(done, total);
    QJsonObject params;
    params.insert(L("type"), L("progress"));
    params.insert(L("id"), mCurrentId);
    params.insert(L("done"), done);
    params.insert(L("total"), total);
    QJsonObject message;
    message.insert(L("jsonrpc"), L("2.0"));
    message.insert(L("method"), L("event"));
    message.insert(L("params"), params);
    for (auto it = mClients.begin(); it != mClients.end(); ++it) {
        Client &c = it.value();
        if (!c.authenticated || !c.socket)
            continue;
        const bool subscribed = c.subscribed && (c.eventTypes.isEmpty() || c.eventTypes.contains(L("progress")));
        const bool requester = mCurrentWantsProgress && c.socket == mCurrentSocket;
        if (!subscribed && !requester)
            continue;
        send(c.socket, message);
        c.socket->flush();
    }
}

void Server::noteEdited(const QRect &rect, int level)
{
    if (!rect.isValid())
        return;
    if (mDepth > 0) {
        mEditRect = mEditRect.isValid() ? mEditRect.united(rect) : rect;
        mEditLevel = level;
        return;
    }
    mEditRect = rect;
    mEditLevel = level;
    finishEdits(QString());
}

void Server::recordEdit(const QString &method, const QJsonObject &params,
                        const QJsonValue &result, const Context &ctx)
{
    Q_UNUSED(method)
    QRect r = ctx.changed;
    int level = ctx.changedLevel;
    if (!r.isValid()) {
        r = inferEditRect(params, result);
        level = inferEditLevel(params);
    }
    if (!r.isValid())
        return;
    mEditRect = mEditRect.isValid() ? mEditRect.united(r) : r;
    mEditLevel = level;
}

void Server::finishEdits(const QString &method)
{
    if (!mEditRect.isValid())
        return;
    mLastEdited = mEditRect;
    mLastEditedLevel = mEditLevel;
    mEditRect = QRect();
    QJsonObject r = rectJson(mLastEdited);
    r.insert(L("level"), mLastEditedLevel);
    mResponseEdited = r;
    emit edited(mLastEdited, mLastEditedLevel);
    QJsonObject ev;
    ev.insert(L("rect"), rectJson(mLastEdited));
    ev.insert(L("level"), mLastEditedLevel);
    if (!method.isEmpty())
        ev.insert(L("method"), method);
    emitEvent(QStringLiteral("edited"), ev);
}

QStringList Server::suggestMethods(const QString &name) const
{
    QStringList all = mMethodOrder;
    all << L("auth") << L("events.subscribe");
    return closestNames(name, all);
}

QJsonArray Server::validateParams(const QString &methodName, const QJsonObject &params,
                                  QJsonArray *warnings) const
{
    QJsonArray problems;
    auto it = mMethods.constFind(methodName);
    if (it == mMethods.constEnd()) {
        const QStringList s = suggestMethods(methodName);
        QJsonObject p;
        p.insert(L("code"), int(MethodNotFound));
        p.insert(L("message"), s.isEmpty()
                 ? QStringLiteral("Unknown method '%1'").arg(methodName)
                 : QStringLiteral("Unknown method '%1' (did you mean '%2'?)").arg(methodName, s.first()));
        p.insert(L("didYouMean"), QJsonArray::fromStringList(s));
        problems.append(p);
        return problems;
    }
    const QJsonObject schema = it.value().params;
    const QJsonObject props = schema.value(L("properties")).toObject();
    for (const QJsonValue &r : schema.value(L("required")).toArray()) {
        const QString key = r.toString();
        if (params.contains(key))
            continue;
        QJsonObject p;
        p.insert(L("code"), int(InvalidParams));
        p.insert(L("param"), key);
        p.insert(L("message"), QStringLiteral("%1: missing required parameter '%2'").arg(methodName, key));
        problems.append(p);
    }
    static const QStringList common = {L("dryRun"), L("label"), L("capture"), L("doc"), L("editor"),
                                       L("progress"), L("progressEvery")};
    for (auto p = params.begin(); p != params.end(); ++p) {
        const QString key = p.key();
        if (!props.contains(key)) {
            if (common.contains(key) || !warnings)
                continue;
            const QStringList s = closestNames(key, props.keys());
            QJsonObject w;
            w.insert(L("param"), key);
            w.insert(L("message"), s.isEmpty()
                     ? QStringLiteral("%1: unknown parameter '%2' (ignored)").arg(methodName, key)
                     : QStringLiteral("%1: unknown parameter '%2' (did you mean '%3'?)").arg(methodName, key, s.first()));
            w.insert(L("didYouMean"), QJsonArray::fromStringList(s));
            warnings->append(w);
            continue;
        }
        const QJsonObject propSchema = props.value(key).toObject();
        QString expected;
        if (!schemaAccepts(propSchema, p.value(), &expected)) {
            QJsonObject e;
            e.insert(L("code"), int(InvalidParams));
            e.insert(L("param"), key);
            e.insert(L("expected"), expected);
            e.insert(L("got"), jsonTypeName(p.value()));
            e.insert(L("message"), QStringLiteral("%1: parameter '%2' must be %3, got %4")
                     .arg(methodName, key, expected, jsonTypeName(p.value())));
            problems.append(e);
            continue;
        }
        const QJsonObject items = propSchema.value(L("items")).toObject();
        if (p.value().isArray() && !items.isEmpty()) {
            const QJsonArray a = p.value().toArray();
            for (int i = 0; i < a.size(); ++i) {
                if (schemaAccepts(items, a.at(i), &expected))
                    continue;
                QJsonObject e;
                e.insert(L("code"), int(InvalidParams));
                e.insert(L("param"), QStringLiteral("%1[%2]").arg(key).arg(i));
                e.insert(L("expected"), expected);
                e.insert(L("got"), jsonTypeName(a.at(i)));
                e.insert(L("message"), QStringLiteral("%1: %2[%3] must be %4, got %5")
                         .arg(methodName, key).arg(i).arg(expected, jsonTypeName(a.at(i))));
                problems.append(e);
                break;
            }
        }
    }
    return problems;
}

QString Server::sessionFilePath(const QString &editor)
{
    return QDir(configDirectory()).absoluteFilePath(editor + QStringLiteral(".session.json"));
}

QJsonObject Server::defaultSessionSave()
{
    QJsonObject views;
    if (hasMethod(L("view.get"))) {
        try {
            const QJsonObject v = call(L("view.get"), QJsonObject()).toObject();
            for (const QJsonValue &d : v.value(L("docs")).toArray())
                views.insert(d.toObject().value(L("path")).toString(), d);
        } catch (const Error &) {
        }
    }
    QJsonArray docs;
    if (hasMethod(L("doc.list"))) {
        const QJsonObject list = call(L("doc.list"), QJsonObject()).toObject();
        for (const QJsonValue &v : list.value(L("docs")).toArray()) {
            const QJsonObject o = v.toObject();
            const QString path = o.value(L("path")).toString();
            if (path.isEmpty())
                continue;
            QJsonObject entry;
            entry.insert(L("path"), path);
            entry.insert(L("active"), o.value(L("active")).toBool(false));
            if (views.contains(path))
                entry.insert(L("view"), views.value(path));
            docs.append(entry);
        }
    }
    QJsonObject session;
    session.insert(L("docs"), docs);
    return session;
}

void Server::defaultSessionRestore(const QJsonObject &session)
{
    QString active;
    for (const QJsonValue &v : session.value(L("docs")).toArray()) {
        const QJsonObject o = v.toObject();
        const QString path = o.value(L("path")).toString();
        if (path.isEmpty() || !QFileInfo::exists(path) || !hasMethod(L("doc.open")))
            continue;
        try {
            QJsonObject open;
            open.insert(L("path"), path);
            call(L("doc.open"), open);
            const QJsonObject view = o.value(L("view")).toObject();
            if (view.contains(L("x")) && view.contains(L("y")) && hasMethod(L("view.center"))) {
                QJsonObject center;
                center.insert(L("x"), view.value(L("x")));
                center.insert(L("y"), view.value(L("y")));
                if (view.contains(L("level")))
                    center.insert(L("level"), view.value(L("level")));
                call(L("view.center"), center);
            }
            if (view.value(L("scale")).toDouble(0) > 0 && hasMethod(L("view.zoom"))) {
                QJsonObject zoom;
                zoom.insert(L("scale"), view.value(L("scale")));
                call(L("view.zoom"), zoom);
            }
        } catch (const Error &e) {
            qWarning().noquote() << "pzbridge: could not reopen" << path << e.message;
        }
        if (o.value(L("active")).toBool(false))
            active = path;
    }
    if (!active.isEmpty() && hasMethod(L("doc.activate"))) {
        try {
            QJsonObject a;
            a.insert(L("path"), active);
            call(L("doc.activate"), a);
        } catch (const Error &) {
        }
    }
}

bool Server::saveSession()
{
    QJsonObject session;
    try {
        session = mSessionSave ? mSessionSave() : defaultSessionSave();
    } catch (const Error &e) {
        qWarning().noquote() << "pzbridge: could not save the session:" << e.message;
        return false;
    }
    QJsonObject o;
    o.insert(L("savedAt"), double(QDateTime::currentMSecsSinceEpoch()));
    o.insert(L("editor"), mEditor);
    o.insert(L("session"), session);
    QDir().mkpath(configDirectory());
    QSaveFile file(sessionFilePath(mEditor));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return file.commit();
}

void Server::restoreSession()
{
    if (mPendingSession.isEmpty())
        return;
    if (mProcessing || mDepth > 0 || QApplication::activeModalWidget()) {
        QTimer::singleShot(500, this, &Server::restoreSession);
        return;
    }
    const QJsonObject session = mPendingSession;
    mPendingSession = QJsonObject();
    mProcessing = true;
    try {
        if (mSessionRestore)
            mSessionRestore(session);
        else
            defaultSessionRestore(session);
    } catch (const Error &e) {
        qWarning().noquote() << "pzbridge: session restore failed:" << e.message;
    } catch (const std::exception &e) {
        qWarning().noquote() << "pzbridge: session restore failed:" << e.what();
    }
    mProcessing = false;
    QJsonObject ev;
    ev.insert(L("docs"), session.value(L("docs")).toArray().size());
    emitEvent(QStringLiteral("session.restored"), ev);
    if (!mQueue.isEmpty())
        QTimer::singleShot(0, this, &Server::processQueue);
}

QUndoStack *Server::undoStack() const
{
    return mUndoStackProvider ? mUndoStackProvider() : nullptr;
}

QImage Server::capture(const QJsonObject &params) const
{
    if (mCaptureProvider)
        return mCaptureProvider(params);
    if (mMainWindow)
        return mMainWindow->grab().toImage();
    return QImage();
}

void Server::emitEvent(const QString &type, const QJsonObject &data)
{
    QJsonObject params = data;
    params.insert(L("type"), type);
    QJsonObject message;
    message.insert(L("jsonrpc"), L("2.0"));
    message.insert(L("method"), L("event"));
    message.insert(L("params"), params);
    for (auto it = mClients.begin(); it != mClients.end(); ++it) {
        Client &c = it.value();
        if (!c.authenticated || !c.subscribed || !c.socket)
            continue;
        if (!c.eventTypes.isEmpty() && !c.eventTypes.contains(type))
            continue;
        send(c.socket, message);
        if (mDepth > 0)
            c.socket->flush();
    }
}

void Server::ensureUndoStackConnected()
{
    QUndoStack *stack = undoStack();
    if (stack == mConnectedStack)
        return;
    if (mConnectedStack)
        disconnect(mConnectedStack, nullptr, this, nullptr);
    mConnectedStack = stack;
    if (!stack)
        return;
    connect(stack, &QUndoStack::indexChanged, this, [this](int index) {
        QJsonObject o;
        o.insert(L("source"), mDepth > 0 ? L("bridge") : L("user"));
        o.insert(L("undoIndex"), index);
        emitEvent(QStringLiteral("doc.changed"), o);
    });
    connect(stack, &QUndoStack::cleanChanged, this, [this](bool clean) {
        if (clean)
            emitEvent(QStringLiteral("doc.saved"));
    });
}

void Server::onNewConnection()
{
    while (QTcpSocket *socket = mServer->nextPendingConnection()) {
        Client c;
        c.socket = socket;
        mClients.insert(socket, c);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { onReadyRead(socket); });
        connect(socket, &QTcpSocket::disconnected, this, [this, socket]() { onDisconnected(socket); });
    }
}

void Server::onDisconnected(QTcpSocket *socket)
{
    mClients.remove(socket);
    socket->deleteLater();
}

void Server::onReadyRead(QTcpSocket *socket)
{
    auto it = mClients.find(socket);
    if (it == mClients.end())
        return;
    it->buffer.append(socket->readAll());
    if (it->buffer.size() > MaxLineBytes) {
        send(socket, errorObject(QJsonValue(), InvalidRequest, QStringLiteral("Message too large")));
        socket->disconnectFromHost();
        return;
    }
    int newline;
    while ((newline = it->buffer.indexOf('\n')) >= 0) {
        const QByteArray line = it->buffer.left(newline).trimmed();
        it->buffer.remove(0, newline + 1);
        if (line.isEmpty())
            continue;
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError) {
            send(socket, errorObject(QJsonValue(), ParseError, parseError.errorString()));
            continue;
        }
        if (it->authenticated && doc.isObject()
                && isImmediate(doc.object().value(L("method")).toString())) {
            Client local = it.value();
            const QJsonObject response = handleMessage(doc.object(), &local);
            if (!response.isEmpty())
                send(socket, response);
            it = mClients.find(socket);
            if (it == mClients.end())
                return;
            continue;
        }
        Pending p;
        p.socket = socket;
        p.message = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
        enqueue(p);
    }
}

void Server::enqueue(const Pending &pending)
{
    mQueue.append(pending);
    mQueue.last().queuedAt = QDateTime::currentMSecsSinceEpoch();
    QTimer::singleShot(0, this, &Server::processQueue);
}

void Server::processQueue()
{
    // Requests run one at a time. A nested event loop (a dialog, a progress
    // window, a batch pumping events) only queues new requests, it never runs
    // them re-entrantly.
    if (mProcessing)
        return;
    mProcessing = true;
    while (!mQueue.isEmpty()) {
        if (mPaused)
            break;
        QWidget *modal = QApplication::activeModalWidget();
        if (modal || QWidget::mouseGrabber()) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            for (int i = 0; i < mQueue.size();) {
                if (now - mQueue.at(i).queuedAt < BusyAfterMs) {
                    ++i;
                    continue;
                }
                const Pending stale = mQueue.takeAt(i);
                QJsonObject data = retryData(true, modal ? "dialog" : "mouse");
                if (modal)
                    data.insert(L("dialog"), modal->windowTitle());
                respondError(stale, Busy, modal
                             ? QStringLiteral("The editor has a dialog open (%1); try again").arg(modal->windowTitle())
                             : QStringLiteral("The editor is busy with a mouse drag; try again"), data);
            }
            if (!mQueue.isEmpty())
                QTimer::singleShot(200, this, &Server::processQueue);
            break;
        }
        const Pending p = mQueue.takeFirst();
        const QJsonObject message = p.message.toObject();
        const QJsonObject params = message.value(L("params")).toObject();
        const QString methodName = p.message.isArray() ? L("batch") : message.value(L("method")).toString();
        mCancelRequested = false;

        auto mit = mMethods.constFind(methodName);
        if (mStepMode && mit != mMethods.constEnd() && mit->mutates
                && methodName != QLatin1String("batch") && !params.value(L("dryRun")).toBool(false)) {
            try {
                waitForStep(methodName, params.value(L("label")).toString());
            } catch (const Error &e) {
                respondError(p, e.code, e.message, e.data);
                mCancelRequested = false;
                continue;
            }
        }

        mCurrentSocket = p.socket;
        mCurrentId = p.inboxFile.isEmpty() ? message.value(L("id"))
                                           : QJsonValue(QFileInfo(p.inboxFile).completeBaseName());
        mCurrentWantsProgress = params.value(L("progress")).toBool(false);
        if (!p.inboxFile.isEmpty()) {
            Client inboxClient;
            inboxClient.authenticated = true;
            QJsonValue response;
            if (p.message.isArray()) {
                QJsonObject batch;
                batch.insert(L("jsonrpc"), L("2.0"));
                batch.insert(L("id"), QFileInfo(p.inboxFile).completeBaseName());
                batch.insert(L("method"), L("batch"));
                QJsonArray commands;
                for (const QJsonValue &v : p.message.toArray())
                    commands.append(v);
                QJsonObject batchParams;
                batchParams.insert(L("commands"), commands);
                batch.insert(L("params"), batchParams);
                response = handleMessage(batch, &inboxClient);
            } else {
                response = handleMessage(p.message, &inboxClient);
            }
            finishInboxRequest(p.inboxFile, response);
        } else if (p.socket && mClients.contains(p.socket.data())) {
            // A copy: nested event processing may add clients and rehash the table.
            Client local = mClients.value(p.socket.data());
            const QJsonObject response = handleMessage(p.message, &local);
            auto it = mClients.find(p.socket.data());
            if (it != mClients.end()) {
                it->authenticated = local.authenticated;
                it->subscribed = local.subscribed;
                it->eventTypes = local.eventTypes;
            }
            if (!response.isEmpty() && p.socket)
                send(p.socket, response);
        }
        mCurrentSocket = nullptr;
        mCurrentId = QJsonValue();
        mCurrentWantsProgress = false;
        mCancelRequested = false;
    }
    mProcessing = false;
}

QJsonObject Server::handleMessage(const QJsonValue &message, Client *client)
{
    QElapsedTimer timer;
    timer.start();
    auto timed = [&timer](QJsonObject response) {
        if (!response.isEmpty())
            response.insert(L("ms"), int(timer.elapsed()));
        return response;
    };
    if (!message.isObject())
        return timed(errorObject(QJsonValue(), InvalidRequest, QStringLiteral("Expected a JSON-RPC object")));
    const QJsonObject o = message.toObject();
    const QJsonValue id = o.value(L("id"));
    const QString method = o.value(L("method")).toString();
    const QJsonObject params = o.value(L("params")).toObject();
    if (method.isEmpty())
        return timed(errorObject(id, InvalidRequest, QStringLiteral("Missing method")));

    if (method == QLatin1String("auth")) {
        if (params.value(L("token")).toString() != mToken || mToken.isEmpty())
            return timed(errorObject(id, Unauthorized, QStringLiteral("Invalid token")));
        client->authenticated = true;
        QJsonObject r;
        r.insert(L("ok"), true);
        r.insert(L("protocol"), L(ProtocolVersion));
        return timed(resultObject(id, r));
    }
    if (!client->authenticated)
        return timed(errorObject(id, Unauthorized, QStringLiteral("Send auth first")));

    if (method == QLatin1String("events.subscribe")) {
        client->subscribed = true;
        client->eventTypes.clear();
        for (const QJsonValue &v : params.value(L("types")).toArray())
            client->eventTypes.insert(v.toString());
        QJsonObject r;
        r.insert(L("ok"), true);
        return timed(resultObject(id, r));
    }

    const bool quiet = isImmediate(method);
    const QString label = params.value(L("label")).toString(QStringLiteral("API: ") + method);
    if (!quiet)
        emit commandStarted(method, label);
    try {
        const QJsonValue result = dispatch(method, params, true);
        if (!quiet)
            emit commandFinished(method, true, QString(), int(timer.elapsed()));
        if (id.isUndefined())
            return QJsonObject();
        QJsonObject response = resultObject(id, result);
        if (!quiet && !mResponseEdited.isEmpty())
            response.insert(L("edited"), mResponseEdited);
        return timed(response);
    } catch (const Error &e) {
        if (!quiet)
            emit commandFinished(method, false, e.message, int(timer.elapsed()));
        return timed(errorObject(id, e.code, e.message, e.data));
    } catch (const std::exception &e) {
        if (!quiet)
            emit commandFinished(method, false, QString::fromUtf8(e.what()), int(timer.elapsed()));
        return timed(errorObject(id, InternalError, QString::fromUtf8(e.what())));
    }
}

QJsonValue Server::call(const QString &method, const QJsonObject &params)
{
    return dispatch(method, params, mDepth == 0);
}

QJsonValue Server::dispatch(const QString &methodName, const QJsonObject &params, bool topLevel)
{
    auto it = mMethods.constFind(methodName);
    if (it == mMethods.constEnd()) {
        const QStringList suggestions = suggestMethods(methodName);
        QJsonObject data;
        data.insert(L("didYouMean"), QJsonArray::fromStringList(suggestions));
        throw Error(MethodNotFound, suggestions.isEmpty()
                    ? QStringLiteral("Unknown method '%1'").arg(methodName)
                    : QStringLiteral("Unknown method '%1' (did you mean '%2'?)").arg(methodName, suggestions.first()),
                    data);
    }
    const Method method = it.value();

    Context ctx;
    ctx.method = methodName;
    ctx.dryRun = params.value(L("dryRun")).toBool(false);
    ctx.label = params.value(L("label")).toString(QStringLiteral("API: ") + methodName);

    if (topLevel && ctx.dryRun && methodName != QLatin1String("batch")) {
        QJsonArray warnings;
        const QJsonArray problems = validateParams(methodName, params, &warnings);
        if (!problems.isEmpty()) {
            QJsonObject data;
            data.insert(L("problems"), problems);
            if (!warnings.isEmpty())
                data.insert(L("warnings"), warnings);
            throw Error(InvalidParams, problems.first().toObject().value(L("message")).toString(), data);
        }
    }

    const bool outermost = mDepth == 0;
    if (outermost) {
        mEditRect = QRect();
        mResponseEdited = QJsonObject();
    }

    QUndoStack *stack = method.mutates ? undoStack() : nullptr;
    const bool openMacro = method.mutates && !ctx.dryRun && stack && topLevel
            && mDepth == 0 && !mUserMacroOpen;
    const int indexBefore = stack ? stack->index() : 0;

    ++mDepth;
    if (openMacro)
        stack->beginMacro(ctx.label);
    QJsonValue result;
    try {
        result = method.handler(params, ctx);
    } catch (...) {
        if (openMacro) {
            stack->endMacro();
            // Roll back whatever the failed call already applied.
            if (stack->index() > indexBefore) {
                stack->undo();
                dropRedoEntries(stack);
            }
        }
        --mDepth;
        if (outermost)
            mEditRect = QRect();
        throw;
    }
    if (method.mutates && !ctx.dryRun)
        recordEdit(methodName, params, result, ctx);
    if (openMacro) {
        stack->endMacro();
        // An empty macro still leaves an entry; drop it when nothing changed.
        if (stack->index() > indexBefore && stack->command(stack->index() - 1)
                && stack->command(stack->index() - 1)->childCount() == 0) {
            const bool wasClean = stack->cleanIndex() == indexBefore;
            stack->undo();
            dropRedoEntries(stack);
            if (wasClean)
                stack->setClean();
            mEditRect = QRect();
        }
    }
    --mDepth;
    if (outermost)
        finishEdits(methodName);

    const QJsonValue capture = params.value(L("capture"));
    if (topLevel && (capture.toBool(false) || capture.isObject())) {
        const QImage image = this->capture(capture.toObject());
        QJsonObject r = result.isObject() ? result.toObject() : QJsonObject();
        if (!result.isObject() && !result.isUndefined() && !result.isNull())
            r.insert(L("value"), result);
        QJsonObject c;
        c.insert(L("pngBase64"), pngBase64(image));
        c.insert(L("width"), image.width());
        c.insert(L("height"), image.height());
        r.insert(L("capture"), c);
        result = r;
    }
    return result;
}

QJsonValue Server::runBatch(const QJsonObject &p, Context &ctx)
{
    const QJsonArray list = p.value(L("commands")).toArray();
    const bool stopOnError = boolParam(p, "stopOnError", true);
    const int delayMs = qBound(0, intParam(p, "delayMs", 0), 5000);
    const int every = qMax(1, intParam(p, "progressEvery", 50));
    const int total = list.size();
    QJsonArray results, problems, warnings;
    int failedAt = -1;
    QElapsedTimer clock;
    clock.start();
    qint64 lastPump = 0, lastProgress = 0;
    bool progressSent = false;
    auto addProblem = [&](int index, const QString &method, QJsonObject problem) {
        problem.insert(L("index"), index);
        problem.insert(L("method"), method);
        problems.append(problem);
    };
    for (int i = 0; i < total; ++i) {
        if (clock.elapsed() - lastPump >= 250) {
            pumpEvents();
            lastPump = clock.elapsed();
        }
        throwIfCancelled(i, total);
        waitWhilePaused();
        throwIfCancelled(i, total);

        const QJsonObject cmd = list.at(i).toObject();
        const QString method = cmd.value(L("method")).toString();
        QJsonObject params = cmd.value(L("params")).toObject();
        if (method == QLatin1String("batch") || method.startsWith(QLatin1String("undo."))) {
            if (!ctx.dryRun)
                throw Error(InvalidParams, QStringLiteral("'%1' is not allowed inside batch").arg(method));
            QJsonObject err;
            err.insert(L("code"), int(InvalidParams));
            err.insert(L("message"), QStringLiteral("'%1' is not allowed inside batch").arg(method));
            addProblem(i, method, err);
            QJsonObject r;
            r.insert(L("error"), err);
            results.append(r);
            continue;
        }
        if (ctx.dryRun) {
            QJsonArray itemWarnings;
            const QJsonArray itemProblems = validateParams(method, params, &itemWarnings);
            for (const QJsonValue &w : itemWarnings) {
                QJsonObject o = w.toObject();
                o.insert(L("index"), i);
                o.insert(L("method"), method);
                warnings.append(o);
            }
            if (!itemProblems.isEmpty()) {
                for (const QJsonValue &v : itemProblems)
                    addProblem(i, method, v.toObject());
                QJsonObject r;
                r.insert(L("error"), itemProblems.first());
                results.append(r);
                continue;
            }
            params.insert(L("dryRun"), true);
        } else if (mStepMode) {
            waitForStep(method, QStringLiteral("%1 (%2/%3)").arg(method).arg(i + 1).arg(total));
        }
        try {
            results.append(dispatch(method, params, false));
        } catch (const Error &e) {
            if (e.code == Cancelled)
                throw;
            QJsonObject err;
            err.insert(L("code"), e.code);
            err.insert(L("message"), e.message);
            if (ctx.dryRun) {
                QJsonObject problem = err;
                if (!e.data.isUndefined() && !e.data.isNull())
                    problem.insert(L("data"), e.data);
                addProblem(i, method, problem);
                QJsonObject r;
                r.insert(L("error"), err);
                results.append(r);
                continue;
            }
            if (stopOnError) {
                QJsonObject data;
                data.insert(L("failedAt"), i);
                data.insert(L("error"), err);
                data.insert(L("results"), results);
                if (!e.data.isUndefined() && !e.data.isNull())
                    data.insert(L("errorData"), e.data);
                throw Error(e.code, QStringLiteral("Command %1 (%2) failed: %3").arg(i).arg(method, e.message), data);
            }
            QJsonObject r;
            r.insert(L("error"), err);
            results.append(r);
            if (failedAt < 0)
                failedAt = i;
        }
        const int done = i + 1;
        if (done < total && (done % every == 0 || clock.elapsed() - lastProgress >= 250)) {
            emitProgress(done, total);
            lastProgress = clock.elapsed();
            progressSent = true;
        }
        if (delayMs > 0 && !ctx.dryRun && done < total) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < delayMs) {
                pumpEvents();
                throwIfCancelled(done, total);
                waitWhilePaused();
            }
            lastPump = clock.elapsed();
        }
    }
    if (progressSent)
        emitProgress(total, total);
    QJsonObject r;
    r.insert(L("results"), results);
    if (failedAt >= 0)
        r.insert(L("failedAt"), failedAt);
    if (ctx.dryRun) {
        r.insert(L("dryRun"), true);
        r.insert(L("ok"), problems.isEmpty());
        r.insert(L("count"), total);
        r.insert(L("problems"), problems);
        if (!warnings.isEmpty())
            r.insert(L("warnings"), warnings);
    }
    return r;
}

void Server::send(QTcpSocket *socket, const QJsonObject &message)
{
    if (!socket || socket->state() != QAbstractSocket::ConnectedState)
        return;
    QByteArray line = QJsonDocument(message).toJson(QJsonDocument::Compact);
    line.append('\n');
    socket->write(line);
}

QJsonValue Server::actionList() const
{
    QJsonArray actions;
    if (!mMainWindow)
        return actions;
    QSet<QString> seen;
    const QList<QAction*> all = mMainWindow->findChildren<QAction*>();
    for (QAction *a : all) {
        const QString name = a->objectName();
        if (name.isEmpty() || seen.contains(name) || a->isSeparator())
            continue;
        seen.insert(name);
        QJsonObject o;
        o.insert(L("name"), name);
        o.insert(L("text"), a->text().remove(QLatin1Char('&')));
        o.insert(L("checkable"), a->isCheckable());
        o.insert(L("checked"), a->isChecked());
        o.insert(L("enabled"), a->isEnabled());
        o.insert(L("shortcut"), a->shortcut().toString());
        actions.append(o);
    }
    return actions;
}

QJsonValue Server::actionTrigger(const QJsonObject &params)
{
    const QString name = stringParam(params, "name");
    if (!mMainWindow)
        throw Error(InternalError, QStringLiteral("No main window"));
    QAction *action = nullptr;
    for (QAction *a : mMainWindow->findChildren<QAction*>()) {
        if (a->objectName() == name) {
            action = a;
            break;
        }
    }
    if (!action)
        throw Error(NotFound, QStringLiteral("Unknown action '%1'").arg(name));
    if (name.contains(QLatin1String("Undo"), Qt::CaseInsensitive)
            || name.contains(QLatin1String("Redo"), Qt::CaseInsensitive))
        throw Error(InvalidParams, QStringLiteral("Use undo.undo / undo.redo instead of '%1'").arg(name));
    if (!action->isEnabled())
        throw Error(Busy, QStringLiteral("Action '%1' is disabled now").arg(name), retryData(false));

    // Actions must never leave a dialog waiting for a click. If one opens,
    // it is closed at once and the call reports it.
    bool dialogClosed = false;
    QString dialogTitle;
    QTimer guard;
    guard.setInterval(50);
    connect(&guard, &QTimer::timeout, this, [&]() {
        if (QWidget *modal = QApplication::activeModalWidget()) {
            dialogClosed = true;
            dialogTitle = modal->windowTitle();
            modal->close();
        }
    });
    guard.start();
    const QJsonValue checked = params.value(L("checked"));
    if (action->isCheckable() && checked.isBool())
        action->setChecked(checked.toBool());
    else
        action->trigger();
    guard.stop();

    if (dialogClosed)
        throw Error(Busy, QStringLiteral("Action '%1' opened a dialog (%2), which was closed. Use a typed method instead.")
                    .arg(name, dialogTitle), retryData(false, "dialog"));
    QJsonObject r;
    r.insert(L("ok"), true);
    r.insert(L("checked"), action->isChecked());
    return r;
}

void Server::pollInbox()
{
    if (mInboxRoot.isEmpty())
        return;
    QDir dir(QDir(mInboxRoot).absoluteFilePath(mEditor));
    const QStringList files = dir.entryList(QStringList() << QStringLiteral("*.json"),
                                            QDir::Files, QDir::Name);
    for (const QString &name : files) {
        const QString path = dir.absoluteFilePath(name);
        if (mInboxInFlight.contains(path))
            continue;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QByteArray bytes = file.readAll();
        file.close();
        QJsonParseError parseError;
        const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseError);
        mInboxInFlight.insert(path);
        if (parseError.error != QJsonParseError::NoError) {
            // The writer may still be copying the file: retry until it has
            // been unchanged for 5 seconds.
            if (QFileInfo(path).lastModified().msecsTo(QDateTime::currentDateTime()) < 5000) {
                mInboxInFlight.remove(path);
                continue;
            }
            finishInboxRequest(path, errorObject(QJsonValue(), ParseError, parseError.errorString()));
            continue;
        }
        Pending p;
        p.inboxFile = path;
        p.message = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
        enqueue(p);
    }
}

static void extractCaptures(QJsonValue &value, const QString &pngBase, int &counter)
{
    if (value.isObject()) {
        QJsonObject o = value.toObject();
        if (o.contains(QStringLiteral("pngBase64"))) {
            const QString path = counter == 0 ? pngBase + QStringLiteral(".png")
                                              : pngBase + QStringLiteral("_%1.png").arg(counter);
            ++counter;
            QFile png(path);
            if (png.open(QIODevice::WriteOnly)) {
                png.write(QByteArray::fromBase64(o.value(QStringLiteral("pngBase64")).toString().toLatin1()));
                png.close();
            }
            o.remove(QStringLiteral("pngBase64"));
            o.insert(QStringLiteral("path"), QDir::toNativeSeparators(path));
        }
        for (auto it = o.begin(); it != o.end(); ++it) {
            QJsonValue child = it.value();
            if (child.isObject() || child.isArray()) {
                extractCaptures(child, pngBase, counter);
                it.value() = child;
            }
        }
        value = o;
    } else if (value.isArray()) {
        QJsonArray a = value.toArray();
        for (int i = 0; i < a.size(); ++i) {
            QJsonValue child = a.at(i);
            extractCaptures(child, pngBase, counter);
            a.replace(i, child);
        }
        value = a;
    }
}

void Server::finishInboxRequest(const QString &file, const QJsonValue &response)
{
    const QFileInfo info(file);
    QDir outDir(QDir(mInboxRoot).absoluteFilePath(QStringLiteral("../pzed_outbox/") + mEditor));
    QDir().mkpath(outDir.absolutePath());
    const QString base = outDir.absoluteFilePath(info.completeBaseName());
    QJsonValue value = response;
    int counter = 0;
    extractCaptures(value, base, counter);
    QSaveFile out(base + QStringLiteral(".json"));
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(value.toObject()).toJson(QJsonDocument::Indented));
        out.commit();
    }
    const QString done = QDir(info.absolutePath()).absoluteFilePath(QStringLiteral("done/") + info.fileName());
    QFile::remove(done);
    if (!QFile::rename(file, done))
        QFile::remove(file);
    mInboxInFlight.remove(file);
}

QJsonObject Server::bridgeStatus() const
{
    QJsonObject r;
    r.insert(L("port"), int(mPort));
    r.insert(L("listening"), mServer && mServer->isListening());
    r.insert(L("listenRetries"), mListenAttempts);
    r.insert(L("tokenSource"), mTokenSource);
    r.insert(L("tokenFile"), QDir::toNativeSeparators(mTokenFile));
    r.insert(L("inbox"), QDir::toNativeSeparators(mInboxRoot));
    r.insert(L("configFile"), QDir::toNativeSeparators(
                 QDir(configDirectory()).absoluteFilePath(L("config.json"))));
    QJsonObject next = readConfig();
    next.remove(L("token")); // never echo the secret
    r.insert(L("config"), next);
    return r;
}

void Server::registerCoreMethods()
{
    addMethod(QStringLiteral("app.ping"), QStringLiteral("Check the editor answers."), false, QJsonObject(),
              [](const QJsonObject &, Context &) -> QJsonValue {
        QJsonObject r;
        r.insert(L("pong"), true);
        r.insert(L("t"), QDateTime::currentMSecsSinceEpoch());
        return r;
    });

    addMethod(QStringLiteral("app.info"), QStringLiteral("Editor name, version, protocol and open documents."), false, QJsonObject(),
              [this](const QJsonObject &, Context &) -> QJsonValue {
        QJsonObject r = mInfoProvider ? mInfoProvider() : QJsonObject();
        r.insert(L("editor"), mEditor);
        r.insert(L("version"), mVersion.isEmpty() ? QCoreApplication::applicationVersion() : mVersion);
        r.insert(L("protocol"), L(ProtocolVersion));
        r.insert(L("port"), int(mPort));
        r.insert(L("paused"), mPaused);
        r.insert(L("stepMode"), mStepMode);
        r.insert(L("queued"), mQueue.size());
        r.insert(L("bridge"), bridgeStatus());
        if (mLastEdited.isValid()) {
            QJsonObject e = rectJson(mLastEdited);
            e.insert(L("level"), mLastEditedLevel);
            r.insert(L("lastEdited"), e);
        }
        return r;
    });

    {
        QJsonObject props;
        props.insert(L("force"), schemaType("boolean", L("Close even with unsaved changes (they are lost)")));
        addMethod(QStringLiteral("app.quit"),
                  QStringLiteral("Close this editor the normal way (settings saved, next start is not a crash recovery). "
                                 "Refuses with unsaved changes unless force. Use this instead of killing the process."),
                  false, schemaObject(props),
                  [this](const QJsonObject &p, Context &ctx) -> QJsonValue {
            const bool force = boolParam(p, "force", false);
            const QStringList dirty = modifiedDocuments();
            if (!force && !dirty.isEmpty()) {
                QJsonObject data;
                data.insert(L("retryable"), false);
                data.insert(L("modified"), QJsonArray::fromStringList(dirty));
                throw Error(Busy, QStringLiteral("Unsaved changes. Save first (doc.save) or pass force=true."), data);
            }
            if (!ctx.dryRun) {
                // After the answer is sent.
                QTimer::singleShot(200, qApp, [this, force]() {
                    if (!closeMainWindow(force)) {
                        qWarning().noquote() << "pzbridge: app.quit: the window refused to close";
                        return;
                    }
                    shutdownForRestart();
                    QCoreApplication::exit(0);
                });
            }
            QJsonObject r;
            r.insert(L("quitting"), !ctx.dryRun);
            r.insert(L("discarded"), QJsonArray::fromStringList(force ? dirty : QStringList()));
            return r;
        });
    }

    addMethod(QStringLiteral("app.bridge"),
              QStringLiteral("Where this editor's API takes its token and inbox from, and what the next start will use (config.json)."),
              false, QJsonObject(),
              [this](const QJsonObject &, Context &) -> QJsonValue { return bridgeStatus(); });

    {
        QJsonObject props;
        props.insert(L("tokenFile"), schemaType("string", L("File with the token every start should use (empty string: forget it)")));
        props.insert(L("inbox"), schemaType("string", L("Inbox folder every start should poll (empty string: no inbox)")));
        props.insert(L("applyNow"), schemaType("boolean", L("Also switch this running editor to the new token/inbox (default true)")));
        addMethod(QStringLiteral("app.setBridge"),
                  QStringLiteral("Save the token file and inbox used on every start of the editors (config.json), so the API comes back after any restart without environment variables."),
                  false, schemaObject(props),
                  [this](const QJsonObject &p, Context &ctx) -> QJsonValue {
            QJsonObject changes;
            if (p.contains(L("tokenFile"))) {
                const QString file = p.value(L("tokenFile")).toString();
                if (!file.isEmpty() && readTokenFile(file).isEmpty())
                    throw Error(InvalidParams, QStringLiteral("Token file is missing or empty: %1").arg(file));
                changes.insert(L("tokenFile"), file.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                               : QJsonValue(QDir::toNativeSeparators(file)));
                if (!file.isEmpty())
                    changes.insert(L("token"), QJsonValue::Null);
            }
            if (p.contains(L("inbox"))) {
                const QString inbox = p.value(L("inbox")).toString();
                changes.insert(L("inboxRoot"), inbox.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                               : QJsonValue(QDir::toNativeSeparators(inbox)));
            }
            if (!ctx.dryRun && !changes.isEmpty()) {
                if (!writeConfig(changes))
                    throw Error(InternalError, QStringLiteral("Could not write %1")
                                .arg(QDir(configDirectory()).absoluteFilePath(L("config.json"))));
                if (boolParam(p, "applyNow", true)) {
                    // The answer to this call still uses the connection that
                    // was authenticated with the old token.
                    if (p.contains(L("tokenFile")) && qEnvironmentVariable("PZBRIDGE_TOKEN").isEmpty()
                            && qEnvironmentVariable("PZBRIDGE_TOKEN_FILE").isEmpty())
                        loadToken();
                    if (p.contains(L("inbox")) && qEnvironmentVariable("PZBRIDGE_INBOX").isEmpty())
                        loadInbox();
                    if (mPort)
                        writeDiscoveryFile();
                }
            }
            return bridgeStatus();
        });
    }

    auto queueStatus = [this]() {
        QJsonObject r;
        r.insert(L("paused"), mPaused);
        r.insert(L("stepMode"), mStepMode);
        r.insert(L("waitingStep"), mWaitingStep);
        if (mWaitingStep)
            r.insert(L("waiting"), mWaitingText);
        r.insert(L("queued"), mQueue.size());
        r.insert(L("executing"), mProcessing);
        return r;
    };
    addMethod(QStringLiteral("queue.status"), QStringLiteral("Queue state: paused, step mode, command waiting for Apply, queued requests."),
              false, QJsonObject(),
              [queueStatus](const QJsonObject &, Context &) -> QJsonValue { return queueStatus(); });
    addMethod(QStringLiteral("queue.pause"), QStringLiteral("Hold the queue: queued requests, and the running batch between two items, wait until queue.resume."),
              false, QJsonObject(),
              [this, queueStatus](const QJsonObject &, Context &ctx) -> QJsonValue {
        if (!ctx.dryRun)
            setPaused(true);
        return queueStatus();
    });
    addMethod(QStringLiteral("queue.resume"), QStringLiteral("Release a paused queue."), false, QJsonObject(),
              [this, queueStatus](const QJsonObject &, Context &ctx) -> QJsonValue {
        if (!ctx.dryRun)
            setPaused(false);
        return queueStatus();
    });
    addMethod(QStringLiteral("queue.cancel"), QStringLiteral("Stop the running batch between two items (it answers Cancelled and is undone) and drop the queued requests."),
              false, QJsonObject(),
              [this](const QJsonObject &, Context &ctx) -> QJsonValue {
        QJsonObject r;
        const bool running = mDepth > 1 || mWaitingStep;
        r.insert(L("running"), running);
        r.insert(L("dropped"), ctx.dryRun ? mQueue.size() : cancelAll());
        return r;
    });
    addMethod(QStringLiteral("queue.step"), QStringLiteral("In step mode, apply the command that is waiting (same as Apply in the API dock)."),
              false, QJsonObject(),
              [this](const QJsonObject &, Context &ctx) -> QJsonValue {
        QJsonObject r;
        r.insert(L("approved"), mWaitingStep);
        if (mWaitingStep)
            r.insert(L("command"), mWaitingText);
        if (!ctx.dryRun)
            approveStep();
        return r;
    });
    QJsonObject stepProps;
    stepProps.insert(L("enabled"), schemaType("boolean", QStringLiteral("Omit to just read")));
    addMethod(QStringLiteral("view.stepMode"), QStringLiteral("Step mode: each command waits for Apply in the API dock (or queue.step). Off by default."),
              false, schemaObject(stepProps),
              [this](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const bool enabled = boolParam(p, "enabled", mStepMode);
        if (!ctx.dryRun)
            setStepMode(enabled);
        QJsonObject r;
        r.insert(L("enabled"), ctx.dryRun ? enabled : mStepMode);
        return r;
    });

    addMethod(QStringLiteral("app.methods"), QStringLiteral("Every method with its JSON Schema."), false, QJsonObject(),
              [this](const QJsonObject &, Context &) -> QJsonValue {
        QJsonArray list;
        QJsonObject authParams;
        authParams.insert(L("token"), schemaType("string"));
        QJsonObject auth;
        auth.insert(L("name"), L("auth"));
        auth.insert(L("description"), L("Authenticate the connection. Must be the first message."));
        auth.insert(L("mutates"), false);
        auth.insert(L("params"), schemaObject(authParams, QStringList() << L("token")));
        list.append(auth);
        QJsonObject sub;
        QJsonObject subParams;
        QJsonObject types = schemaType("array");
        types.insert(L("items"), schemaType("string"));
        subParams.insert(L("types"), types);
        sub.insert(L("name"), L("events.subscribe"));
        sub.insert(L("description"), L("Receive event notifications on this connection."));
        sub.insert(L("mutates"), false);
        sub.insert(L("params"), schemaObject(subParams));
        list.append(sub);
        for (const QString &name : mMethodOrder) {
            const Method &m = mMethods[name];
            QJsonObject o;
            o.insert(L("name"), m.name);
            o.insert(L("description"), m.description);
            o.insert(L("mutates"), m.mutates);
            o.insert(L("params"), m.params);
            if (!m.result.isEmpty())
                o.insert(L("result"), m.result);
            list.append(o);
        }
        QJsonObject r;
        r.insert(L("methods"), list);
        return r;
    });

    addMethod(QStringLiteral("undo.history"), QStringLiteral("Undo stack entries of the active document."), false, QJsonObject(),
              [this](const QJsonObject &, Context &) -> QJsonValue {
        QUndoStack *stack = undoStack();
        if (!stack)
            throw Error(NoDocument, QStringLiteral("No document is open"));
        QJsonArray entries;
        for (int i = 0; i < stack->count(); ++i) {
            QJsonObject e;
            e.insert(L("text"), stack->text(i));
            entries.append(e);
        }
        QJsonObject r;
        r.insert(L("index"), stack->index());
        r.insert(L("clean"), stack->isClean());
        r.insert(L("entries"), entries);
        return r;
    });

    QJsonObject stepsProps;
    stepsProps.insert(L("steps"), schemaType("integer", QStringLiteral("How many steps, default 1")));
    auto undoRedo = [this](bool redo) {
        return [this, redo](const QJsonObject &p, Context &) -> QJsonValue {
            QUndoStack *stack = undoStack();
            if (!stack)
                throw Error(NoDocument, QStringLiteral("No document is open"));
            if (mUserMacroOpen)
                throw Error(Busy, QStringLiteral("Close the open undo.begin first"), retryData(false));
            const int steps = qMax(1, intParam(p, "steps", 1));
            for (int i = 0; i < steps; ++i) {
                if (redo ? !stack->canRedo() : !stack->canUndo())
                    break;
                redo ? stack->redo() : stack->undo();
            }
            QJsonObject r;
            r.insert(L("index"), stack->index());
            return r;
        };
    };
    addMethod(QStringLiteral("undo.undo"), QStringLiteral("Undo steps in the active document."), false,
              schemaObject(stepsProps), undoRedo(false));
    addMethod(QStringLiteral("undo.redo"), QStringLiteral("Redo steps in the active document."), false,
              schemaObject(stepsProps), undoRedo(true));

    QJsonObject labelProps;
    labelProps.insert(L("label"), schemaType("string"));
    addMethod(QStringLiteral("undo.begin"), QStringLiteral("Group every following call into one undo step until undo.end."), false,
              schemaObject(labelProps, QStringList() << L("label")),
              [this](const QJsonObject &p, Context &) -> QJsonValue {
        QUndoStack *stack = undoStack();
        if (!stack)
            throw Error(NoDocument, QStringLiteral("No document is open"));
        if (mUserMacroOpen)
            throw Error(Busy, QStringLiteral("undo.begin is already open"), retryData(false));
        stack->beginMacro(stringParam(p, "label"));
        mUserMacroOpen = true;
        QJsonObject r;
        r.insert(L("ok"), true);
        return r;
    });
    addMethod(QStringLiteral("undo.end"), QStringLiteral("Close the group opened by undo.begin."), false, QJsonObject(),
              [this](const QJsonObject &, Context &) -> QJsonValue {
        QUndoStack *stack = undoStack();
        if (!mUserMacroOpen || !stack)
            throw Error(InvalidRequest, QStringLiteral("No undo.begin is open"));
        stack->endMacro();
        mUserMacroOpen = false;
        QJsonObject r;
        r.insert(L("ok"), true);
        return r;
    });

    QJsonObject batchProps;
    QJsonObject commands = schemaType("array", QStringLiteral("[{method, params}]"));
    QJsonObject cmdProps;
    cmdProps.insert(L("method"), schemaType("string"));
    cmdProps.insert(L("params"), schemaType("object"));
    commands.insert(L("items"), schemaObject(cmdProps, QStringList() << L("method")));
    batchProps.insert(L("commands"), commands);
    batchProps.insert(L("label"), schemaType("string"));
    batchProps.insert(L("stopOnError"), schemaType("boolean", QStringLiteral("Default true. On error the whole batch is undone.")));
    batchProps.insert(L("delayMs"), schemaType("integer", QStringLiteral("Pause between commands so the user can watch")));
    batchProps.insert(L("progress"), schemaType("boolean", QStringLiteral("Send progress events {id, done, total} to this connection")));
    batchProps.insert(L("progressEvery"), schemaType("integer", QStringLiteral("Progress every N commands (default 50; also every 250 ms)")));
    Method batch;
    batch.name = QStringLiteral("batch");
    batch.description = QStringLiteral("Run many commands in one call and one undo step.");
    batch.mutates = true;
    batch.params = schemaObject(batchProps, QStringList() << L("commands"));
    batch.handler = [this](const QJsonObject &p, Context &ctx) -> QJsonValue {
        return runBatch(p, ctx);
    };
    addMethod(batch);

    addMethod(QStringLiteral("action.list"), QStringLiteral("Every menu and toolbar action by name."), false, QJsonObject(),
              [this](const QJsonObject &, Context &) -> QJsonValue {
        QJsonObject r;
        r.insert(L("actions"), actionList());
        return r;
    });
    QJsonObject triggerProps;
    triggerProps.insert(L("name"), schemaType("string", QStringLiteral("Action objectName from action.list")));
    triggerProps.insert(L("checked"), schemaType("boolean", QStringLiteral("For checkable actions")));
    addMethod(QStringLiteral("action.trigger"), QStringLiteral("Run a menu action. Actions that open a dialog are refused."), true,
              schemaObject(triggerProps, QStringList() << L("name")),
              [this](const QJsonObject &p, Context &ctx) -> QJsonValue {
        if (ctx.dryRun) {
            QJsonObject r;
            r.insert(L("dryRun"), true);
            return r;
        }
        return actionTrigger(p);
    });

    QJsonObject captureProps;
    captureProps.insert(L("path"), schemaType("string", QStringLiteral("Save PNG here instead of returning base64")));
    captureProps.insert(L("x"), schemaType("integer"));
    captureProps.insert(L("y"), schemaType("integer"));
    captureProps.insert(L("w"), schemaType("integer"));
    captureProps.insert(L("h"), schemaType("integer"));
    captureProps.insert(L("level"), schemaType("integer"));
    captureProps.insert(L("window"), schemaType("boolean", QStringLiteral("Whole editor window instead of the map view")));
    addMethod(QStringLiteral("view.capture"), QStringLiteral("Screenshot of the view as PNG."), false,
              schemaObject(captureProps),
              [this](const QJsonObject &p, Context &) -> QJsonValue {
        QImage image;
        if (p.value(L("window")).toBool(false) && mMainWindow)
            image = mMainWindow->grab().toImage();
        else
            image = capture(p);
        if (image.isNull())
            throw Error(InternalError, QStringLiteral("Nothing to capture"));
        QJsonObject r;
        r.insert(L("width"), image.width());
        r.insert(L("height"), image.height());
        const QString path = p.value(L("path")).toString();
        if (!path.isEmpty()) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            if (!image.save(path, "PNG"))
                throw Error(InternalError, QStringLiteral("Could not write %1").arg(path));
            r.insert(L("path"), QDir::toNativeSeparators(path));
        } else {
            r.insert(L("pngBase64"), pngBase64(image));
        }
        return r;
    });
}

} // namespace PzBridge
