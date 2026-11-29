#include "pzbridgeserver.h"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUndoStack>
#include <QWidget>

namespace PzBridge {

static const int MaxLineBytes = 64 * 1024 * 1024;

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

void Server::loadToken()
{
    mToken = qEnvironmentVariable("PZBRIDGE_TOKEN");
    if (!mToken.isEmpty())
        return;
    QDir().mkpath(configDirectory());
    QFile file(QDir(configDirectory()).absoluteFilePath(QStringLiteral("token")));
    if (file.open(QIODevice::ReadOnly)) {
        mToken = QString::fromUtf8(file.readAll()).trimmed();
        file.close();
    }
    if (mToken.isEmpty()) {
        QString token;
        for (int i = 0; i < 4; ++i)
            token += QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16, QLatin1Char('0'));
        mToken = token;
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            file.write(mToken.toUtf8());
            file.close();
        }
    }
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

    mServer = new QTcpServer(this);
    connect(mServer, &QTcpServer::newConnection, this, &Server::onNewConnection);
    if (!mServer->listen(QHostAddress::LocalHost, port)) {
        qWarning().noquote() << "pzbridge: could not listen on 127.0.0.1:" << port
                             << mServer->errorString();
        return false;
    }
    mPort = mServer->serverPort();
    writeDiscoveryFile();
    qInfo().noquote() << "pzbridge:" << mEditor << "listening on 127.0.0.1:" << mPort;

    mInboxRoot = qEnvironmentVariable("PZBRIDGE_INBOX");
    if (mInboxRoot.isEmpty()) {
        QFile config(QDir(configDirectory()).absoluteFilePath(QStringLiteral("config.json")));
        if (config.open(QIODevice::ReadOnly)) {
            const QJsonObject o = QJsonDocument::fromJson(config.readAll()).object();
            mInboxRoot = o.value(QStringLiteral("inboxRoot")).toString();
        }
    }
    if (!mInboxRoot.isEmpty()) {
        QDir().mkpath(QDir(mInboxRoot).absoluteFilePath(mEditor + QStringLiteral("/done")));
        mInboxTimer = new QTimer(this);
        mInboxTimer->setInterval(500);
        connect(mInboxTimer, &QTimer::timeout, this, &Server::pollInbox);
        mInboxTimer->start();
        qInfo().noquote() << "pzbridge: inbox" << mInboxRoot;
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
        Pending p;
        p.socket = socket;
        p.message = doc.isArray() ? QJsonValue(doc.array()) : QJsonValue(doc.object());
        enqueue(p);
    }
}

void Server::enqueue(const Pending &pending)
{
    mQueue.append(pending);
    QTimer::singleShot(0, this, &Server::processQueue);
}

void Server::processQueue()
{
    // Requests run one at a time. A nested event loop (a dialog, a progress
    // window) only queues new requests, it never runs them re-entrantly.
    if (mProcessing)
        return;
    mProcessing = true;
    while (!mQueue.isEmpty()) {
        if (QApplication::activeModalWidget() || QWidget::mouseGrabber()) {
            QTimer::singleShot(200, this, &Server::processQueue);
            break;
        }
        const Pending p = mQueue.takeFirst();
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
                QJsonObject params;
                params.insert(L("commands"), commands);
                batch.insert(L("params"), params);
                response = handleMessage(batch, &inboxClient);
            } else {
                response = handleMessage(p.message, &inboxClient);
            }
            finishInboxRequest(p.inboxFile, response);
            continue;
        }
        if (!p.socket)
            continue;
        auto it = mClients.find(p.socket.data());
        if (it == mClients.end())
            continue;
        const QJsonObject response = handleMessage(p.message, &it.value());
        if (!response.isEmpty() && p.socket)
            send(p.socket, response);
    }
    mProcessing = false;
}

QJsonObject Server::handleMessage(const QJsonValue &message, Client *client)
{
    if (!message.isObject())
        return errorObject(QJsonValue(), InvalidRequest, QStringLiteral("Expected a JSON-RPC object"));
    const QJsonObject o = message.toObject();
    const QJsonValue id = o.value(L("id"));
    const QString method = o.value(L("method")).toString();
    const QJsonObject params = o.value(L("params")).toObject();
    if (method.isEmpty())
        return errorObject(id, InvalidRequest, QStringLiteral("Missing method"));

    if (method == QLatin1String("auth")) {
        if (params.value(L("token")).toString() != mToken || mToken.isEmpty())
            return errorObject(id, Unauthorized, QStringLiteral("Invalid token"));
        client->authenticated = true;
        QJsonObject r;
        r.insert(L("ok"), true);
        return resultObject(id, r);
    }
    if (!client->authenticated)
        return errorObject(id, Unauthorized, QStringLiteral("Send auth first"));

    if (method == QLatin1String("events.subscribe")) {
        client->subscribed = true;
        client->eventTypes.clear();
        for (const QJsonValue &v : params.value(L("types")).toArray())
            client->eventTypes.insert(v.toString());
        QJsonObject r;
        r.insert(L("ok"), true);
        return resultObject(id, r);
    }

    QElapsedTimer timer;
    timer.start();
    const QString label = params.value(L("label")).toString(QStringLiteral("API: ") + method);
    emit commandStarted(method, label);
    try {
        const QJsonValue result = dispatch(method, params, true);
        emit commandFinished(method, true, QString(), int(timer.elapsed()));
        if (id.isUndefined())
            return QJsonObject();
        return resultObject(id, result);
    } catch (const Error &e) {
        emit commandFinished(method, false, e.message, int(timer.elapsed()));
        return errorObject(id, e.code, e.message, e.data);
    } catch (const std::exception &e) {
        emit commandFinished(method, false, QString::fromUtf8(e.what()), int(timer.elapsed()));
        return errorObject(id, InternalError, QString::fromUtf8(e.what()));
    }
}

QJsonValue Server::call(const QString &method, const QJsonObject &params)
{
    return dispatch(method, params, mDepth == 0);
}

QJsonValue Server::dispatch(const QString &methodName, const QJsonObject &params, bool topLevel)
{
    auto it = mMethods.constFind(methodName);
    if (it == mMethods.constEnd())
        throw Error(MethodNotFound, QStringLiteral("Unknown method '%1'").arg(methodName));
    const Method &method = it.value();
    if (method.mutates && mPaused)
        throw Error(Paused, QStringLiteral("Paused by the user in the editor"));

    Context ctx;
    ctx.method = methodName;
    ctx.dryRun = params.value(L("dryRun")).toBool(false);
    ctx.label = params.value(L("label")).toString(QStringLiteral("API: ") + methodName);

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
        throw;
    }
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
        }
    }
    --mDepth;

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
        throw Error(Busy, QStringLiteral("Action '%1' is disabled now").arg(name));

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
                    .arg(name, dialogTitle));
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
                throw Error(Busy, QStringLiteral("Close the open undo.begin first"));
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
            throw Error(Busy, QStringLiteral("undo.begin is already open"));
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
    Method batch;
    batch.name = QStringLiteral("batch");
    batch.description = QStringLiteral("Run many commands in one call and one undo step.");
    batch.mutates = true;
    batch.params = schemaObject(batchProps, QStringList() << L("commands"));
    batch.handler = [this](const QJsonObject &p, Context &ctx) -> QJsonValue {
        const QJsonArray list = p.value(L("commands")).toArray();
        const bool stopOnError = boolParam(p, "stopOnError", true);
        const int delayMs = qBound(0, intParam(p, "delayMs", 0), 5000);
        QJsonArray results;
        int failedAt = -1;
        for (int i = 0; i < list.size(); ++i) {
            const QJsonObject cmd = list.at(i).toObject();
            const QString method = cmd.value(L("method")).toString();
            if (method == QLatin1String("batch") || method.startsWith(QLatin1String("undo.")))
                throw Error(InvalidParams, QStringLiteral("'%1' is not allowed inside batch").arg(method));
            QJsonObject params = cmd.value(L("params")).toObject();
            if (ctx.dryRun)
                params.insert(L("dryRun"), true);
            try {
                results.append(dispatch(method, params, false));
            } catch (const Error &e) {
                QJsonObject err;
                err.insert(L("code"), e.code);
                err.insert(L("message"), e.message);
                if (stopOnError) {
                    QJsonObject data;
                    data.insert(L("failedAt"), i);
                    data.insert(L("error"), err);
                    data.insert(L("results"), results);
                    throw Error(e.code, QStringLiteral("Command %1 (%2) failed: %3").arg(i).arg(method, e.message), data);
                }
                QJsonObject r;
                r.insert(L("error"), err);
                results.append(r);
                if (failedAt < 0)
                    failedAt = i;
            }
            if (delayMs > 0 && i + 1 < list.size()) {
                QElapsedTimer t;
                t.start();
                while (t.elapsed() < delayMs)
                    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 20);
            }
        }
        QJsonObject r;
        r.insert(L("results"), results);
        if (failedAt >= 0)
            r.insert(L("failedAt"), failedAt);
        return r;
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
