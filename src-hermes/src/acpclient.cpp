#include "acpclient.h"
#include "acptransport.h"
#include "confighistory.h"
#include "sessioncatalog.h"
#include "hermessetup.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonValue>
#include <QStandardPaths>
#include <QTimer>
#include <QtGlobal>

namespace {
// JSON-RPC 2.0 standard error codes.
constexpr int kMethodNotFound = -32601;

QString textOfContentBlocks(const QJsonArray &blocks) {
    // ACP tool-call content: [{type:"content", content:{type:"text", text}}, ...]
    // plus diff/terminal blocks we don't render here. Unknown types are skipped.
    QString text;
    for (const auto &c : blocks) {
        const auto co = c.toObject();
        if (co.value("type").toString() == QLatin1String("content")) {
            text += co.value("content").toObject().value("text").toString();
        } else if (co.value("type").toString() == QLatin1String("text")) {
            text += co.value("text").toString();
        }
    }
    return text;
}

// One ACP ContentBlock (or nested {"type":"content","content":{...}} block)
// reduced to image payloads. Hermes uses {"type":"image","data":<base64>,
// "mimeType":...} for image blocks in agent messages and tool results.
struct AcpImageBlock {
    QByteArray data;   // decoded raw image bytes
    QString mimeType;
};

void appendImageBlocks(const QJsonObject &block, QList<AcpImageBlock> &out) {
    const QString type = block.value("type").toString();
    if (type == QLatin1String("content")) {
        appendImageBlocks(block.value("content").toObject(), out);
        return;
    }
    if (type != QLatin1String("image")) return;
    const QString b64 = block.value("data").toString();
    if (b64.isEmpty()) return;
    const QByteArray bytes = QByteArray::fromBase64(b64.toLatin1());
    if (bytes.isEmpty()) return;
    QString mime = block.value("mimeType").toString();
    if (mime.isEmpty()) mime = block.value("mime_type").toString();
    out.append(AcpImageBlock{bytes, mime});
}

QList<AcpImageBlock> imageBlocksOfContent(const QJsonObject &content) {
    QList<AcpImageBlock> out;
    appendImageBlocks(content, out);
    return out;
}

QList<AcpImageBlock> imageBlocksOfContent(const QJsonArray &blocks) {
    QList<AcpImageBlock> out;
    for (const auto &c : blocks) appendImageBlocks(c.toObject(), out);
    return out;
}

qint64 toInt64(const QJsonValue &v) {
    // Token counts can exceed int range; JSON numbers arrive as doubles.
    return v.isDouble() ? static_cast<qint64>(v.toDouble()) : v.toVariant().toLongLong();
}
} // namespace

AcpClient::AcpClient(QObject *parent) : QObject(parent) {
    qRegisterMetaType<AcpClient::PermissionRequest>("AcpClient::PermissionRequest");
    qRegisterMetaType<QList<AcpClient::SessionInfo>>("QList<SessionInfo>");
}

AcpClient::~AcpClient() {
    // Don't notify listeners that may already be half-destroyed.
    blockSignals(true);
    shutdown();
}

// ─── Executable resolution ────────────────────────────────────────────────

QString AcpClient::resolveExecutable(const QString &requested) {
    if (!requested.trimmed().isEmpty()) return requested.trimmed();

    const QString fromEnv = qEnvironmentVariable("HERMES_BIN").trimmed();
    if (!fromEnv.isEmpty()) return fromEnv;

    // PATH first, so whatever `hermes` the user's shell runs (and whatever
    // `hermes update` keeps current) is what we run.
    const QString onPath = QStandardPaths::findExecutable(QStringLiteral("hermes"));
    if (!onPath.isEmpty()) return onPath;

    // A GUI-launched app often inherits a much smaller PATH than a login
    // shell, so also look in the standard install locations (the same layout
    // the Hermes installer and the Electron shell use). These are install
    // locations, not versions: the launcher in them is kept current by
    // `hermes update`.
    const QStringList dirs = HermesSetup::standardExecutableDirs(HermesSetup::Environment::current());
    const QString found = QStandardPaths::findExecutable(QStringLiteral("hermes"), dirs);
    if (!found.isEmpty()) return found;

    // Last resort: let the OS resolve it (and fail with a clear error).
    return QStringLiteral("hermes");
}

QString AcpClient::resolvedExecutable() const { return m_resolvedExecutable; }

void AcpClient::setRemote(const QString &destination, const QStringList &sshOptions,
                          const QString &remoteExecutable) {
    m_remoteHost = destination.trimmed();
    m_sshOptions = sshOptions;
    m_remoteExe = remoteExecutable.trimmed().isEmpty() ? QStringLiteral("hermes")
                                                       : remoteExecutable.trimmed();
}

void AcpClient::clearRemote() {
    m_remoteHost.clear();
    m_sshOptions.clear();
    m_remoteExe = QStringLiteral("hermes");
}

QString AcpClient::transportDescription() const {
    if (isRemote()) return m_remoteHost + QLatin1String(": ") + m_remoteExe + QLatin1String(" acp");
    return (m_resolvedExecutable.isEmpty() ? resolveExecutable(m_requestedExecutable)
                                          : m_resolvedExecutable)
           + QLatin1String(" acp");
}

// ─── Process lifecycle ────────────────────────────────────────────────────

bool AcpClient::launch(const QString &executable) {
    setRequestedExecutable(executable);
    m_restartAttempt = 0;
    if (m_restartTimer) m_restartTimer->stop();
    return launchInternal();
}

void AcpClient::setRequestedExecutable(const QString &executable) {
    m_requestedExecutable = executable;
}

bool AcpClient::launchInternal() {
    if (m_transport && m_transport->isRunning()) return false;
    if (m_transport) {
        m_transport->disconnect(this);
        m_transport->deleteLater();
        m_transport = nullptr;
    }
    m_stopping = false;
    m_stdoutBuf.clear();
    m_lastStderr.clear();
    m_pending.clear();
    if (!m_forkParentId.isEmpty()) {
        m_forkParentId.clear();
        emit forkFailed(tr("Hermes stopped before the branch was made."));
    }

    // Where the agent lives is the transport's business. A local launch
    // re-resolves the executable every time (an update may have moved it); a
    // remote one names the launcher on the far side and lets ssh resolve it
    // through the remote login shell, which is where a GUI's PATH is thinnest.
    if (isRemote()) {
        m_resolvedExecutable = m_remoteHost + QLatin1Char(':') + m_remoteExe;
        m_transport = new SshProcessTransport(m_remoteHost, m_sshOptions, m_remoteExe, this);
    } else {
        m_resolvedExecutable = resolveExecutable(m_requestedExecutable);
        const QString problem = HermesSetup::executableProblem(m_resolvedExecutable);
        if (!problem.isEmpty()) {
            const QString msg = !m_requestedExecutable.trimmed().isEmpty()
                ? tr("The Hermes executable override “%1” can't be used: %2 "
                     "Check Settings → Hermes Agent, or clear the override.")
                      .arg(m_resolvedExecutable, problem)
                : tr("Hermes isn't installed: %1").arg(problem);
            emit errorOccurred(msg);
            return false;
        }
        m_transport = new LocalProcessTransport(m_resolvedExecutable, this);
    }

    connect(m_transport, &AcpTransport::dataReady, this, &AcpClient::onTransportData);
    // Hermes logs to stderr, and so does ssh. Keep the tail for diagnostics
    // rather than treating it as an error (which would be noise on every run).
    connect(m_transport, &AcpTransport::stderrText, this, [this](const QString &text) {
        m_lastStderr += text;
        if (m_lastStderr.size() > 4000) m_lastStderr = m_lastStderr.right(4000);
    });
    connect(m_transport, &AcpTransport::exited, this, &AcpClient::onTransportExited);

    QString why;
    if (!m_transport->start(&why)) {
        const QString detail = m_lastStderr.trimmed().isEmpty()
                                   ? why
                                   : why + QStringLiteral("\n") + m_lastStderr.trimmed();
        m_transport->disconnect(this);
        m_transport->deleteLater();
        m_transport = nullptr;
        emit errorOccurred(detail);
        return false;
    }

    // Handshake. We offer ACP v1 and no client-side fs/terminal methods; the
    // agent answers with the version and capabilities it will actually use,
    // and everything after this is negotiated from that answer.
    QJsonObject fs;
    fs["readTextFile"] = false;
    fs["writeTextFile"] = false;
    QJsonObject clientCaps;
    clientCaps["fs"] = fs;
    clientCaps["terminal"] = false;
    QJsonObject clientInfo;
    clientInfo["name"] = QStringLiteral("consiglio-hermes");
    clientInfo["title"] = QStringLiteral("Consiglio");
    clientInfo["version"] = QCoreApplication::applicationVersion().isEmpty()
                                ? QStringLiteral("0.1.0")
                                : QCoreApplication::applicationVersion();
    QJsonObject initParams;
    initParams["protocolVersion"] = 1;
    initParams["clientCapabilities"] = clientCaps;
    initParams["clientInfo"] = clientInfo;
    return sendRequest(m_nextReqId++, "initialize", initParams, ReqKind::Initialize);
}

void AcpClient::stopProcess() {
    if (m_restartTimer) m_restartTimer->stop();
    if (!m_transport) return;
    AcpTransport *transport = m_transport;
    m_transport = nullptr;
    transport->disconnect(this);
    transport->stop();
    transport->deleteLater();
    m_connected = false;
    m_pending.clear();
    if (!m_forkParentId.isEmpty()) {
        m_forkParentId.clear();
        emit forkFailed(tr("Hermes stopped before the branch was made."));
    }
    m_stdoutBuf.clear();
}

void AcpClient::shutdown() {
    m_stopping = true;
    m_restoreSessionId.clear();
    m_restoreCwd.clear();
    cancelPendingPermissions(false);
    stopProcess();
    resetSessionState();
}

bool AcpClient::isTransportRunning() const {
    return m_transport && m_transport->isRunning();
}

void AcpClient::prepareRelaunch() {
    if (!isTransportRunning()) return;
    if (!m_sessionId.isEmpty()) {
        m_restoreSessionId = m_sessionId;
        m_restoreCwd = m_sessionCwd;
    }
    if (m_restartTimer) m_restartTimer->stop();
    cancelPendingPermissions(false);
    stopProcess();
    resetSessionState();
}

void AcpClient::restartAgent() {
    if (!m_sessionId.isEmpty()) {
        m_restoreSessionId = m_sessionId;
        m_restoreCwd = m_sessionCwd;
    }
    if (m_busy) failTurn(tr("Hermes was restarted; the turn was interrupted and is not replayed."));
    cancelPendingPermissions(false);
    m_stopping = true;
    stopProcess();
    resetSessionState();
    m_restartAttempt = 0;
    if (!launchInternal()) {
        // A missing/bad executable emits a specific error in launchInternal();
        // retrying the same path cannot fix it. A process that started and then
        // died is handled by onTransportExited(), which schedules its own retry.
        if (!isRemote() && !HermesSetup::executableProblem(resolveExecutable(m_requestedExecutable)).isEmpty())
            return;
        scheduleRestart();
    }
}

void AcpClient::setAutoRestart(bool enabled) {
    m_autoRestart = enabled;
    if (!enabled && m_restartTimer) m_restartTimer->stop();
}

void AcpClient::setRestartBackoff(int initialMs, int maxAttempts) {
    m_restartInitialMs = qMax(1, initialMs);
    m_restartMaxAttempts = qMax(0, maxAttempts);
}

void AcpClient::scheduleRestart() {
    if (!m_autoRestart || m_stopping) return;
    if (m_restartAttempt >= m_restartMaxAttempts) {
        emit agentRestartFailed(tr("Hermes did not come back after %1 attempts. "
                                   "Use Restart Hermes to try again.").arg(m_restartAttempt));
        return;
    }
    const int delay = qMin(m_restartInitialMs << qMin(m_restartAttempt, 4), 8000);
    ++m_restartAttempt;
    if (!m_restartTimer) {
        m_restartTimer = new QTimer(this);
        m_restartTimer->setSingleShot(true);
        connect(m_restartTimer, &QTimer::timeout, this, [this]() {
            if (m_stopping || (m_transport && m_transport->isRunning())) return;
            if (!launchInternal()) {
                if (isRemote()
                    || HermesSetup::executableProblem(resolveExecutable(m_requestedExecutable)).isEmpty())
                    scheduleRestart();
            }
        });
    }
    emit agentRestarting(m_restartAttempt, delay);
    m_restartTimer->start(delay);
}

void AcpClient::onTransportExited(int code, bool crashed) {
    Q_UNUSED(crashed);
    if (sender() != m_transport) return;  // a transport we already let go of

    const bool wasConnected = m_connected;
    const bool wasBusy = m_busy;

    if (m_transport) {
        m_transport->disconnect(this);
        m_transport->deleteLater();
        m_transport = nullptr;
    }
    m_connected = false;
    m_pending.clear();
    if (!m_forkParentId.isEmpty()) {
        m_forkParentId.clear();
        emit forkFailed(tr("Hermes stopped before the branch was made."));
    }
    m_stdoutBuf.clear();
    cancelPendingPermissions(false);

    if (!m_sessionId.isEmpty()) {
        // Re-open this session when the agent comes back (e.g. after an update).
        m_restoreSessionId = m_sessionId;
        m_restoreCwd = m_sessionCwd;
    }
    if (wasBusy) {
        failTurn(tr("Hermes exited during the turn (code %1), possibly to apply an update. "
                    "The turn was interrupted and is not replayed; send it again once reconnected.")
                     .arg(code));
    }
    resetSessionState();

    if (code != 0 && !wasConnected) {
        emit errorOccurred(QStringLiteral("hermes acp exited with code %1").arg(code));
    }
    emit processExited(code);
    scheduleRestart();
}

// ─── Session operations ───────────────────────────────────────────────────

void AcpClient::abandonActiveSession() {
    // Tell the agent to stop the in-flight turn (ACP session/cancel is a
    // notification) and answer any permission prompt it is blocked on.
    if (m_busy && !m_sessionId.isEmpty()) {
        QJsonObject params;
        params["sessionId"] = m_sessionId;
        QJsonObject msg;
        msg["jsonrpc"] = "2.0";
        msg["method"] = "session/cancel";
        msg["params"] = params;
        sendMessage(msg);
    }
    cancelPendingPermissions(true);
    resetSessionState();
}

bool AcpClient::newSession(const QString &cwd) {
    if (!m_connected) return false;
    m_restoreSessionId.clear();
    m_openedExisting = false;
    abandonActiveSession();
    QJsonObject params;
    params["cwd"] = cwd;
    params["mcpServers"] = QJsonArray();
    m_openingSessionId.clear();
    m_openingNew = true;
    m_sessionCwd = cwd;
    return sendRequest(m_nextReqId++, "session/new", params, ReqKind::NewSession);
}

bool AcpClient::resumeSession(const QString &sessionId, const QString &cwd) {
    if (!m_connected || sessionId.isEmpty()) return false;
    m_restoreSessionId.clear();
    abandonActiveSession();
    return openSession(sessionId, cwd, false);
}

bool AcpClient::openSession(const QString &sessionId, const QString &cwd, bool restoring) {
    // Prefer session/resume when advertised; fall back to session/load
    // (agentCapabilities.loadSession). An agent that advertises neither but
    // also predates sessionCapabilities gets the legacy session/resume.
    const QJsonObject sessionCaps = m_agentCaps.value("sessionCapabilities").toObject();
    const bool capsKnown = m_agentCaps.contains("sessionCapabilities");
    QString method;
    ReqKind kind = ReqKind::ResumeSession;
    if (sessionCaps.contains("resume") || (!capsKnown && !m_agentCaps.value("loadSession").toBool())) {
        method = QStringLiteral("session/resume");
    } else if (m_agentCaps.value("loadSession").toBool()) {
        method = QStringLiteral("session/load");
        kind = ReqKind::LoadSession;
    } else {
        const QString msg = tr("This Hermes version can't re-open saved sessions.");
        if (restoring) {
            m_restoreSessionId.clear();
            emit sessionFailed(msg);
        } else {
            QTimer::singleShot(0, this, [this, msg]() { emit sessionFailed(msg); });
        }
        return false;
    }
    QJsonObject params;
    params["sessionId"] = sessionId;
    params["cwd"] = cwd;
    params["mcpServers"] = QJsonArray();
    m_openingSessionId = sessionId;
    m_openingNew = false;
    m_openingRestore = restoring;
    m_openedExisting = true;
    m_sessionCwd = cwd;
    // session/resume and session/load stream the saved transcript back as
    // session/update notifications before answering. That is true for every
    // resume (startup/rail reopen as well as reconnect), so collect the replay
    // every time instead of letting it append onto the transcript as live
    // chunks (and dropping user_message_chunk turns).
    emit sessionRestoreStarted(sessionId);
    return sendRequest(m_nextReqId++, method, params, kind);
}

void AcpClient::requestSessionPage(const QString &cursor) {
    QJsonObject params;
    // Do not send cwd. Hermes v0.23 session/list treats it as an exact-match
    // filter and reads each row's cwd from model_config (often empty), so
    // current sessions in state.db would be dropped.
    if (!cursor.isEmpty()) params["cursor"] = cursor;
    sendRequest(m_nextReqId++, "session/list", params, ReqKind::ListSessions);
}

void AcpClient::finishSessionList() {
    m_listing = false;
    const QList<SessionCatalog::Entry> store = SessionCatalog::readStore(SessionCatalog::defaultHermesHome());
    QList<SessionCatalog::Entry> merged = SessionCatalog::merge(m_listedSessions, store);
    QList<SessionInfo> out;
    out.reserve(merged.size());
    for (const auto &e : merged) {
        SessionInfo info;
        info.id = e.id;
        info.title = e.title;
        info.cwd = e.cwd;
        info.updatedAt = e.updatedAt;
        out.append(info);
    }
    m_listedSessions.clear();
    emit sessionsListed(out);
}

bool AcpClient::listSessions(const QString &cwd) {
    Q_UNUSED(cwd);
    if (!m_connected) return false;
    m_listedSessions.clear();
    if (!canListSessions()) {
        // Still merge the on-disk store so a pre-sessionCapabilities agent
        // surfaces current Hermes sessions.
        m_listing = true;
        QTimer::singleShot(0, this, [this]() { finishSessionList(); });
        return true;
    }
    m_listing = true;
    requestSessionPage(QString());
    return true;
}

bool AcpClient::sendPrompt(const QString &text) {
    if (!m_sessionReady || m_busy) return false;
    if (m_quietReqId >= 0) {
        // A hidden command (command discovery) is finishing; it takes a few
        // milliseconds. Hold the user's prompt and send it right after, so the
        // UI never has to know.
        m_deferredPrompt = text;
        m_hasDeferredPrompt = true;
        m_busy = true;
        return true;
    }
    return dispatchPrompt(text, false);
}

int AcpClient::runQuietCommand(const QString &text) {
    if (!m_sessionReady || text.trimmed().isEmpty()) return 0;
    const QString trimmed = text.trimmed();
    // Configuration-changing commands must be backed up before they run.
    if (!isRemote()) {
        const QString cmd = trimmed.section(QLatin1Char(' '), 0, 0).toLower();
        const bool mutatesConfig = cmd == QLatin1String("/approvals") || cmd == QLatin1String("/personality")
            || cmd == QLatin1String("/busy") || cmd == QLatin1String("/autoprune")
            || (cmd == QLatin1String("/model") && trimmed.contains(QLatin1String("--global")));
        if (mutatesConfig) {
            const ConfigHistory::Result prep = ConfigHistory::instance().prepareWrite(
                QStringLiteral("Snapshot before %1").arg(trimmed));
            if (!prep.ok()) return 0;
        }
    }
    const int token = ++m_nextQuietToken;
    m_quietQueue.append(QuietJob{text, token, false});
    pumpQuietQueue();
    return token;
}

int AcpClient::runSteerCommand(const QString &text) {
    if (!m_sessionReady || text.trimmed().isEmpty()) return 0;
    const int token = ++m_nextQuietToken;
    // Steer has to go in front of queued discovery/seed commands and is
    // allowed to run beside the active prompt.
    m_quietQueue.prepend(QuietJob{text, token, true});
    pumpQuietQueue();
    return token;
}

bool AcpClient::hasQuietWork() const { return m_quietReqId >= 0 || !m_quietQueue.isEmpty(); }

void AcpClient::pumpQuietQueue() {
    // One prompt at a time per session: wait for the user's turn (or another
    // quiet command) to finish first — except an urgent steer, which must
    // reach the running turn.
    if (m_quietReqId >= 0 || !m_sessionReady || m_quietQueue.isEmpty()) {
        return;
    }
    if (m_busy && !m_quietQueue.first().urgent) return;
    const QuietJob next = m_quietQueue.takeFirst();
    m_quietToken = next.token;
    m_quietUrgent = next.urgent;
    if (!dispatchPrompt(next.text, true)) {
        const int token = m_quietToken;
        m_quietToken = 0;
        m_quietUrgent = false;
        emit quietCommandFinished(next.text, QString(), false, token);
    }
}

void AcpClient::finishQuiet(bool ok) {
    const QString command = m_quietCommand;
    const QString output = m_quietOutput;
    const int token = m_quietToken;
    m_quietReqId = -1;
    m_quietToken = 0;
    m_quietUrgent = false;
    m_quietCommand.clear();
    m_quietOutput.clear();
    // Record configuration-changing slash commands in the config history with
    // a message describing the operation. The command output is also ingested
    // by the normal command UI path.
    const QString trimmed = command.trimmed();
    if (ok && !trimmed.isEmpty() && !isRemote()) {
        const QString cmd = trimmed.section(QLatin1Char(' '), 0, 0).toLower();
        const QString arg = trimmed.section(QLatin1Char(' '), 1).trimmed();
        QString msg;
        if (cmd == QLatin1String("/approvals") && !arg.isEmpty())
            msg = QStringLiteral("/approvals: %1").arg(arg);
        else if (cmd == QLatin1String("/personality") && !arg.isEmpty())
            msg = QStringLiteral("/personality: %1").arg(arg);
        else if (cmd == QLatin1String("/busy") && !arg.isEmpty())
            msg = QStringLiteral("/busy: %1").arg(arg);
        else if (cmd == QLatin1String("/autoprune") && !arg.isEmpty())
            msg = QStringLiteral("/autoprune: %1").arg(arg);
        else if (cmd == QLatin1String("/model") && trimmed.contains(QLatin1String("--global"))) {
            const QString model = trimmed.section(QLatin1Char(' '), 1, 1);
            msg = QStringLiteral("model.default -> %1").arg(model);
        }
        if (!msg.isEmpty())
            ConfigHistory::instance().snapshot(msg, true);
    }
    emit quietCommandFinished(command, output, ok, token);
    if (m_hasDeferredPrompt) {
        const QString text = m_deferredPrompt;
        m_deferredPrompt.clear();
        m_hasDeferredPrompt = false;
        m_busy = false;
        if (!dispatchPrompt(text, false)) failTurn(tr("Could not send the prompt to Hermes."));
        return;
    }
    pumpQuietQueue();
}

bool AcpClient::dispatchPrompt(const QString &text, bool quiet) {
    QJsonObject params;
    params["sessionId"] = m_sessionId;
    QJsonArray blocks;
    QJsonObject block;
    block["type"] = "text";
    block["text"] = text;
    blocks.append(block);
    params["prompt"] = blocks;

    const int id = m_nextReqId++;
    if (!sendRequest(id, "session/prompt", params, quiet ? ReqKind::QuietPrompt : ReqKind::Prompt)) {
        return false;
    }
    if (quiet) {
        m_quietReqId = id;
        m_quietCommand = text;
        m_quietOutput.clear();
    } else {
        m_busy = true;
        m_promptReqId = id;
    }
    return true;
}

// ─── Session configuration ────────────────────────────────────────────────

QList<AcpClient::ConfigOption> AcpClient::configOptions() const { return m_configOptions; }
QList<AcpClient::SessionMode> AcpClient::sessionModes() const { return m_modes; }
QString AcpClient::currentModeId() const { return m_currentMode; }
QString AcpClient::currentModelId() const { return m_currentModelId; }
QList<AcpClient::AuthMethod> AcpClient::authMethods() const { return m_authMethods; }
QString AcpClient::sessionCwd() const { return m_sessionCwd; }

void AcpClient::adoptSessionConfig(const QList<ConfigOption> &options, const QList<SessionMode> &modes,
                                   const QString &currentMode, const QStringList &models,
                                   const QString &currentModelId) {
    bool changed = false;
    if (!options.isEmpty()) {
        m_configOptions = options;
        changed = true;
    }
    if (!modes.isEmpty()) {
        m_modes = modes;
        changed = true;
        emit modesChanged();
    }
    if (!currentMode.isEmpty()) {
        m_currentMode = currentMode;
        changed = true;
    }
    if (!models.isEmpty()) m_models = models;
    if (!currentModelId.isEmpty()) m_currentModelId = currentModelId;
    if (changed) {
        rememberSessionConfig();
        emit configOptionsChanged();
    }
}

bool AcpClient::setConfigOption(const QString &configId, const QString &value) {
    if (!m_sessionReady) return false;
    int index = -1;
    for (int i = 0; i < m_configOptions.size(); ++i) {
        if (m_configOptions[i].id == configId) { index = i; break; }
    }
    if (index < 0) return false;
    const QString previous = m_configOptions[index].currentValue;
    if (previous == value) return true;
    // The session model is session-scoped in Hermes (session/set_model); a
    // switch here never rewrites config.yaml, so it must not create a config
    // history snapshot/commit. Global default changes go through HermesConfig.
    if (!isRemote() && configId != QLatin1String("model")) {
        const ConfigHistory::Result prep = ConfigHistory::instance().prepareWrite(
            QStringLiteral("Snapshot before changing %1").arg(configId));
        if (!prep.ok()) {
            emit configChangeFailed(configId, QStringLiteral("Couldn't back up the configuration before "
                                                             "changing it: %1").arg(prep.error));
            return false;
        }
    }
    QJsonObject params;
    params["sessionId"] = m_sessionId;
    params["configId"] = configId;
    params["value"] = value;
    const int id = m_nextReqId++;
    if (!sendRequest(id, "session/set_config_option", params, ReqKind::SetConfigOption)) return false;
    // Optimistic: show the new value now; roll back if the agent refuses.
    m_configOptions[index].currentValue = value;
    m_configChanges.insert(QString::number(id), ConfigChange{configId, previous, value, false});
    emit configOptionsChanged();
    return true;
}

bool AcpClient::setMode(const QString &modeId) {
    if (!m_sessionReady || modeId == m_currentMode) return m_sessionReady;
    QJsonObject params;
    params["sessionId"] = m_sessionId;
    params["modeId"] = modeId;
    const int id = m_nextReqId++;
    if (!sendRequest(id, "session/set_mode", params, ReqKind::SetMode)) return false;
    m_configChanges.insert(QString::number(id), ConfigChange{QString(), m_currentMode, modeId, true});
    m_currentMode = modeId;
    emit modesChanged();
    return true;
}

void AcpClient::parseConfigOptions(const QJsonArray &options) {
    QList<ConfigOption> parsed;
    for (const auto &v : options) {
        const QJsonObject o = v.toObject();
        ConfigOption opt;
        opt.id = o.value("id").toString();
        opt.name = o.value("name").toString();
        opt.description = o.value("description").toString();
        opt.category = o.value("category").toString();
        opt.type = o.value("type").toString();
        const QJsonObject oo = o;
        opt.currentValue = (oo.contains("currentValue") ? oo.value("currentValue")
                                                        : oo.value("current_value")).toVariant().toString();
        // Choices may be flat ({value,name}) or grouped ({group,name,options}).
        for (const auto &c : o.value("options").toArray()) {
            const QJsonObject co = c.toObject();
            if (co.contains("options") && co.value("options").isArray()) {
                const QString group = co.value("name").toString(co.value("group").toString());
                for (const auto &gc : co.value("options").toArray()) {
                    const QJsonObject g = gc.toObject();
                    ConfigChoice choice{g.value("value").toVariant().toString(),
                                        g.value("name").toString(),
                                        g.value("description").toString(), group};
                    if (!choice.value.isEmpty()) opt.choices.append(choice);
                }
            } else {
                ConfigChoice choice{co.value("value").toVariant().toString(),
                                    co.value("name").toString(),
                                    co.value("description").toString(), QString()};
                if (!choice.value.isEmpty()) opt.choices.append(choice);
            }
        }
        if (!opt.id.isEmpty()) parsed.append(opt);
    }
    m_configOptions = parsed;
    if (!parsed.isEmpty()) rememberSessionConfig();
    emit configOptionsChanged();
}

void AcpClient::rememberSessionConfig() {
    // Keep the catalogue under the session it belongs to, so a reconnect for
    // the same session can re-apply it while a different session never gets it.
    if (m_sessionId.isEmpty()) return;
    if (m_configOptions.isEmpty() && m_modes.isEmpty() && m_models.isEmpty()) return;
    if (m_savedSessionId != m_sessionId) {
        m_savedConfigOptions.clear();
        m_savedModes.clear();
        m_savedMode.clear();
        m_savedModels.clear();
        m_savedModelId.clear();
        m_savedSessionId = m_sessionId;
    }
    if (!m_configOptions.isEmpty()) m_savedConfigOptions = m_configOptions;
    if (!m_modes.isEmpty()) {
        m_savedModes = m_modes;
        m_savedMode = m_currentMode;
    }
    if (!m_models.isEmpty()) {
        m_savedModels = m_models;
        m_savedModelId = m_currentModelId;
    }
}

void AcpClient::restoreSessionConfig(const QString &sessionId) {
    if (sessionId.isEmpty() || m_savedSessionId != sessionId) return;
    if (m_configOptions.isEmpty() && !m_savedConfigOptions.isEmpty()) {
        m_configOptions = m_savedConfigOptions;
        emit configOptionsChanged();
    }
    if (m_modes.isEmpty() && !m_savedModes.isEmpty()) {
        m_modes = m_savedModes;
        m_currentMode = m_savedMode;
        emit modesChanged();
    }
    if (m_models.isEmpty() && !m_savedModels.isEmpty()) {
        m_models = m_savedModels;
        if (m_currentModelId.isEmpty()) m_currentModelId = m_savedModelId;
    }
}

void AcpClient::synthesizeModelConfigOption() {
    // A reply can carry the model catalogue without full configOptions
    // (session/resume on some agents). Expose a model picker from the
    // catalogue so the toolbar still offers one; an agent that already sent
    // a model option is left untouched.
    if (m_models.isEmpty()) return;
    for (const auto &o : qAsConst(m_configOptions))
        if (o.category == QLatin1String("model") || o.id == QLatin1String("model")) return;
    ConfigOption opt;
    opt.id = QStringLiteral("model");
    opt.name = tr("Model");
    opt.category = QStringLiteral("model");
    opt.type = QStringLiteral("select");
    opt.currentValue = m_currentModelId;
    for (const QString &model : qAsConst(m_models))
        opt.choices.append(ConfigChoice{model, model, QString(), QString()});
    m_configOptions.append(opt);
    rememberSessionConfig();
    emit configOptionsChanged();
}

void AcpClient::parseSessionConfig(const QJsonObject &result) {
    const QJsonValue configOptions = result.contains("configOptions")
        ? result.value("configOptions") : result.value("config_options");
    if (configOptions.isArray()) parseConfigOptions(configOptions.toArray());
    if (result.contains("modes") && result.value("modes").isObject()) {
        const QJsonObject modes = result.value("modes").toObject();
        m_modes.clear();
        for (const auto &v : modes.value("availableModes").toArray()) {
            const QJsonObject mo = v.toObject();
            SessionMode mode{mo.value("id").toString(), mo.value("name").toString(),
                             mo.value("description").toString()};
            if (!mode.id.isEmpty()) m_modes.append(mode);
        }
        m_currentMode = modes.value("currentModeId").toString();
        if (!m_modes.isEmpty()) rememberSessionConfig();
        emit modesChanged();
    }
}

bool AcpClient::cancelTurn() {
    // ACP session/cancel is a notification; the agent then answers the
    // in-flight session/prompt with stopReason "cancelled".
    if (!m_busy || m_sessionId.isEmpty()) return false;
    if (m_hasDeferredPrompt) {
        // Never reached the agent: just drop it.
        m_deferredPrompt.clear();
        m_hasDeferredPrompt = false;
        m_busy = false;
        emit turnCompleted(QStringLiteral("cancelled"), 0, 0);
        return true;
    }
    QJsonObject params;
    params["sessionId"] = m_sessionId;
    QJsonObject msg;
    msg["jsonrpc"] = "2.0";
    msg["method"] = "session/cancel";
    msg["params"] = params;
    cancelPendingPermissions(true);
    if (!sendMessage(msg)) return false;
    // Agents answer the prompt with "cancelled"; if one never does, don't
    // leave the UI spinning forever.
    const int promptId = m_promptReqId;
    QTimer::singleShot(m_cancelGraceMs, this, [this, promptId]() {
        if (m_busy && m_promptReqId == promptId && promptId >= 0) {
            m_pending.remove(QString::number(promptId));
            m_busy = false;
            m_promptReqId = -1;
            emit turnCompleted(QStringLiteral("cancelled"), 0, 0);
            pumpQuietQueue();
        }
    });
    return true;
}

void AcpClient::setCancelGrace(int ms) { m_cancelGraceMs = qMax(1, ms); }

void AcpClient::stopSession() {
    // ACP has no "close session" RPC: cancel any turn in flight, then reset
    // our side and keep the process warm so another session can be opened.
    m_restoreSessionId.clear();
    abandonActiveSession();
    emit sessionStopped();
}

QString AcpClient::sessionId() const { return m_sessionId; }
QStringList AcpClient::availableModels() const { return m_models; }
QList<AcpClient::SlashCommand> AcpClient::slashCommands() const { return m_commands; }
int AcpClient::contextUsed() const { return m_contextUsed; }
int AcpClient::contextSize() const { return m_contextSize; }
bool AcpClient::isBusy() const { return m_busy; }
bool AcpClient::isReady() const { return m_sessionReady; }
bool AcpClient::isConnected() const { return m_connected; }
int AcpClient::agentProtocolVersion() const { return m_agentProtocol; }
QString AcpClient::agentName() const { return m_agentName; }
QString AcpClient::agentVersion() const { return m_agentVersion; }
QJsonObject AcpClient::agentCapabilities() const { return m_agentCaps; }

bool AcpClient::canListSessions() const {
    // Absent sessionCapabilities = an agent that predates the field: try it
    // and treat "method not found" as "no sessions".
    if (!m_agentCaps.contains("sessionCapabilities")) return true;
    return m_agentCaps.value("sessionCapabilities").toObject().contains("list");
}

bool AcpClient::canForkSessions() const {
    return m_agentCaps.value("sessionCapabilities").toObject().contains("fork");
}

bool AcpClient::forkSession(const QString &cwd) {
    if (!m_connected || !m_sessionReady || m_sessionId.isEmpty() || !canForkSessions()
        || !m_forkParentId.isEmpty())
        return false;
    QJsonObject params;
    params["sessionId"] = m_sessionId;
    params["cwd"] = cwd.isEmpty() ? m_sessionCwd : cwd;
    params["mcpServers"] = QJsonArray();
    m_forkParentId = m_sessionId;
    if (sendRequest(m_nextReqId++, QStringLiteral("session/fork"), params, ReqKind::ForkSession))
        return true;
    m_forkParentId.clear();
    return false;
}

bool AcpClient::canResumeSessions() const {
    if (!m_agentCaps.contains("sessionCapabilities")) return true;
    return m_agentCaps.value("sessionCapabilities").toObject().contains("resume")
        || m_agentCaps.value("loadSession").toBool();
}

void AcpClient::resetSessionState() {
    rememberSessionConfig();   // keep the picker catalogue for a reconnect resume
    if (m_promptReqId >= 0) m_pending.remove(QString::number(m_promptReqId));
    m_promptReqId = -1;
    m_sessionReady = false;
    m_busy = false;
    m_sessionId.clear();
    m_openingSessionId.clear();
    m_openingNew = false;
    m_openingRestore = false;
    m_models.clear();
    m_currentModelId.clear();
    const bool hadCommands = !m_commands.isEmpty();
    m_commands.clear();
    if (m_quietReqId >= 0) m_pending.remove(QString::number(m_quietReqId));
    const QString droppedQuiet = m_quietCommand;
    const int droppedToken = m_quietToken;
    const QList<QuietJob> droppedQueue = m_quietQueue;
    m_quietReqId = -1;
    m_quietToken = 0;
    m_quietUrgent = false;
    m_quietCommand.clear();
    m_quietOutput.clear();
    m_quietQueue.clear();
    m_deferredPrompt.clear();
    m_hasDeferredPrompt = false;
    m_configChanges.clear();
    const bool hadConfig = !m_configOptions.isEmpty() || !m_modes.isEmpty();
    m_configOptions.clear();
    m_modes.clear();
    m_currentMode.clear();
    if (hadConfig) { emit configOptionsChanged(); emit modesChanged(); }
    if (!droppedQuiet.isEmpty()) emit quietCommandFinished(droppedQuiet, QString(), false, droppedToken);
    for (const QuietJob &q : droppedQueue) emit quietCommandFinished(q.text, QString(), false, q.token);
    m_contextUsed = 0;
    m_contextSize = 0;
    // Let the palette drop the previous session's slash commands.
    if (hadCommands) emit commandsUpdated();
}

// ─── Permissions (agent -> client requests) ───────────────────────────────

bool AcpClient::respondPermission(const QString &key, const QString &optionId) {
    auto it = m_permissions.find(key);
    if (it == m_permissions.end()) return false;
    bool offered = false;
    for (const auto &o : it->request.options) offered = offered || o.optionId == optionId;
    if (!offered) return false;
    QJsonObject outcome;
    outcome["outcome"] = QStringLiteral("selected");
    outcome["optionId"] = optionId;
    QJsonObject result;
    result["outcome"] = outcome;
    QJsonObject msg;
    msg["jsonrpc"] = "2.0";
    msg["id"] = it->rpcId;
    msg["result"] = result;
    m_permissions.erase(it);
    return sendMessage(msg);
}

bool AcpClient::cancelPermission(const QString &key) {
    auto it = m_permissions.find(key);
    if (it == m_permissions.end()) return false;
    const QJsonValue rpcId = it->rpcId;
    m_permissions.erase(it);
    QJsonObject outcome;
    outcome["outcome"] = QStringLiteral("cancelled");
    QJsonObject result;
    result["outcome"] = outcome;
    QJsonObject msg;
    msg["jsonrpc"] = "2.0";
    msg["id"] = rpcId;
    msg["result"] = result;
    return sendMessage(msg);
}

QList<AcpClient::PermissionRequest> AcpClient::pendingPermissions() const {
    QList<PermissionRequest> out;
    for (const auto &p : m_permissions) out.append(p.request);
    return out;
}

void AcpClient::cancelPendingPermissions(bool notifyAgent) {
    const QStringList keys = m_permissions.keys();
    for (const QString &key : keys) {
        if (notifyAgent) cancelPermission(key);
        else m_permissions.remove(key);
        emit permissionCancelled(key);
    }
}

bool AcpClient::hasPendingModelChange() const {
    for (auto it = m_configChanges.cbegin(); it != m_configChanges.cend(); ++it) {
        if (!it->mode && it->id == QLatin1String("model")) return true;
    }
    return false;
}

// ─── Wire ─────────────────────────────────────────────────────────────────

QString AcpClient::idKey(const QJsonValue &id) {
    if (id.isDouble()) return QString::number(static_cast<qint64>(id.toDouble()));
    if (id.isString()) return QStringLiteral("s:") + id.toString();
    return QString();
}

bool AcpClient::sendMessage(const QJsonObject &msg) {
    if (!m_transport || !m_transport->isRunning()) return false;
    const QByteArray line = QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';
    m_transport->writeLine(line);
    return true;
}

bool AcpClient::sendRequest(int id, const QString &method, const QJsonObject &params, ReqKind kind) {
    QJsonObject msg;
    msg["jsonrpc"] = "2.0";
    msg["id"] = id;
    msg["method"] = method;
    msg["params"] = params;
    if (!sendMessage(msg)) return false;
    m_pending.insert(QString::number(id), kind);
    return true;
}

void AcpClient::sendErrorResponse(const QJsonValue &id, int code, const QString &message) {
    QJsonObject err;
    err["code"] = code;
    err["message"] = message;
    QJsonObject msg;
    msg["jsonrpc"] = "2.0";
    msg["id"] = id;
    msg["error"] = err;
    sendMessage(msg);
}

void AcpClient::onTransportData(const QByteArray &data) {
    m_stdoutBuf += data;
    int nl;
    while ((nl = m_stdoutBuf.indexOf('\n')) >= 0) {
        const QString line = QString::fromUtf8(m_stdoutBuf.left(nl)).trimmed();
        m_stdoutBuf.remove(0, nl + 1);
        if (!line.isEmpty()) handleLine(line);
        if (!m_transport) break;  // a handler tore the transport down
    }
}

void AcpClient::handleLine(const QString &line) {
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(line.toUtf8(), &err);
    // Non-JSON lines (stray logging) are ignored rather than fatal.
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return;
    const auto msg = doc.object();

    const bool hasId = msg.contains("id") && !msg.value("id").isNull();
    if (msg.contains("method")) {
        // Requests and notifications FROM the agent. A request carries an id
        // in the agent's own id space; it is never a reply to one of ours,
        // even if the numbers happen to collide.
        if (hasId) {
            handleAgentRequest(msg);
        } else if (msg.value("method").toString() == QLatin1String("session/update")) {
            handleUpdate(msg.value("params").toObject());
        }
        // Unknown notifications are ignored (forward compatibility).
        return;
    }
    if (hasId) handleResponse(msg);
}

void AcpClient::handleAgentRequest(const QJsonObject &msg) {
    const QString method = msg.value("method").toString();
    const QJsonValue rpcId = msg.value("id");
    const QJsonObject params = msg.value("params").toObject();

    if (method == QLatin1String("session/request_permission")) {
        PermissionRequest req;
        req.key = idKey(rpcId);
        req.sessionId = params.value("sessionId").toString();
        const QJsonObject tool = params.value("toolCall").toObject();
        req.toolCallId = tool.value("toolCallId").toString();
        req.title = tool.value("title").toString();
        req.detail = textOfContentBlocks(tool.value("content").toArray());
        if (req.detail.isEmpty()) {
            req.detail = tool.value("rawInput").toObject().value("command").toString();
        }
        for (const auto &o : params.value("options").toArray()) {
            const auto oo = o.toObject();
            PermissionOption opt;
            opt.optionId = oo.value("optionId").toString();
            opt.name = oo.value("name").toString();
            opt.kind = oo.value("kind").toString();
            if (!opt.optionId.isEmpty()) req.options.append(opt);
        }
        const bool stale = !req.sessionId.isEmpty() && req.sessionId != m_sessionId
            && req.sessionId != m_openingSessionId;
        // A guarded-model confirmation can arrive with an agent-side session
        // alias while our own model switch is pending. Accept it so the user
        // sees the card and can allow it instead of silently cancelling.
        const bool modelConfirm = req.toolCallId.startsWith(QLatin1String("model-confirm-"))
            || req.title.contains(QLatin1String("Context Switch"))
            || req.title.contains(QLatin1String("Model Selection Warning"))
            || req.title.contains(QLatin1String("Expensive Model Warning"))
            || req.title.contains(QLatin1String("Data-Training Tier Warning"));
        if (req.key.isEmpty() || (stale && !(modelConfirm && hasPendingModelChange())) || req.options.isEmpty()) {
            // Not ours to answer meaningfully: answer "cancelled" so the agent
            // isn't left waiting for its timeout.
            QJsonObject outcome;
            outcome["outcome"] = QStringLiteral("cancelled");
            QJsonObject result;
            result["outcome"] = outcome;
            QJsonObject reply;
            reply["jsonrpc"] = "2.0";
            reply["id"] = rpcId;
            reply["result"] = result;
            sendMessage(reply);
            return;
        }
        m_permissions.insert(req.key, PendingPermission{rpcId, req});
        emit permissionRequested(req);
        return;
    }

    // We advertised no fs/terminal capabilities; anything else is unknown.
    sendErrorResponse(rpcId, kMethodNotFound,
                      QStringLiteral("Method not found: %1").arg(method));
}

QString AcpClient::describeError(int code, const QString &message, const QJsonValue &data) {
    QString details;
    if (data.isObject()) {
        const QJsonObject o = data.toObject();
        details = o.value(QStringLiteral("details")).toString();
        if (details.isEmpty()) details = o.value(QStringLiteral("message")).toString();
    } else if (data.isString()) {
        details = data.toString();
    }
    details = details.trimmed();
    if (code == -32603) {
        if (details == QLatin1String("admitted_turn_failed"))
            return QObject::tr("Hermes couldn't complete this request.");
        if (details == QLatin1String("model_switch_cancelled"))
            return QObject::tr("The model switch was cancelled.");
        if (!details.isEmpty()) {
            QString first = details.section(QLatin1Char('\n'), 0, 0).trimmed();
            if (first.size() > 300) first = first.left(299) + QChar(0x2026);
            return first;
        }
        if (message.isEmpty() || message.compare(QLatin1String("Internal error"), Qt::CaseInsensitive) == 0)
            return QObject::tr("Hermes hit an internal error. Try again; if it keeps happening, run Doctor "
                               "(Settings › Hermes Agent).");
        return message;
    }
    return QStringLiteral("ACP error %1: %2").arg(code).arg(message);
}

void AcpClient::handleResponse(const QJsonObject &msg) {
    const QString key = idKey(msg.value("id"));
    if (!m_pending.contains(key)) return;  // stale or unknown: ignore
    const ReqKind kind = m_pending.take(key);

    if (msg.contains("error")) {
        const auto e = msg.value("error").toObject();
        const int code = e.value("code").toInt();
        const QString text = e.value("message").toString();
        const QString message = describeError(code, text, e.value("data"));
        switch (kind) {
        case ReqKind::Initialize:
            emit errorOccurred(QStringLiteral("Hermes ACP initialize failed: %1").arg(text));
            return;
        case ReqKind::ListSessions:
            if (code == kMethodNotFound) { finishSessionList(); return; }
            m_listing = false;
            m_listedSessions.clear();
            emit errorOccurred(message);
            return;
        case ReqKind::NewSession:
        case ReqKind::ResumeSession:
        case ReqKind::LoadSession:
            if (m_openingRestore) m_restoreSessionId.clear();
            m_openingSessionId.clear();
            m_openingNew = false;
            m_openingRestore = false;
            m_sessionReady = false;
            m_recreatedFrom.clear();
            emit sessionFailed(message);
            return;
        case ReqKind::Prompt:
            if (key == QString::number(m_promptReqId)) {
                failTurn(message);
            }
            return;
        case ReqKind::QuietPrompt:
            if (key == QString::number(m_quietReqId)) {
                // Keep Hermes's reason: what streamed before the error, else
                // the error itself (e.g. unsupported_model_options).
                if (m_quietOutput.trimmed().isEmpty()) {
                    const QString details = e.value("data").toObject().value("details").toString();
                    if (details == QLatin1String("unsupported_model_options"))
                        m_quietOutput = tr("Hermes can't apply those model options over this connection "
                                           "(unsupported_model_options).");
                    else if (!details.isEmpty())
                        m_quietOutput = tr("Hermes couldn't run that: %1 (%2).").arg(text, details);
                    else if (!text.isEmpty())
                        m_quietOutput = tr("Hermes couldn't run that: %1.").arg(text);
                }
                finishQuiet(false);
            }
            return;
        case ReqKind::ForkSession:
            m_forkParentId.clear();
            emit forkFailed(text.isEmpty() ? message : text);
            return;
        case ReqKind::SetConfigOption:
        case ReqKind::SetModel:
        case ReqKind::SetMode: {
            const ConfigChange change = m_configChanges.take(key);
            const QString details = e.value("data").toObject().value("details").toString();
            const QString low = (text + QLatin1Char(' ') + details).toLower();
            const bool cancelled = details == QLatin1String("model_switch_cancelled")
                || low.contains(QLatin1String("model_switch_cancelled"));
            // Older/diverging agents may advertise a model catalogue without
            // accepting session/set_config_option("model"). Fall back once to
            // the dedicated ACP session/set_model method instead of rolling
            // the selection back.
            if (kind == ReqKind::SetConfigOption && !change.mode
                && change.id == QLatin1String("model") && !change.fallbackTried && !cancelled
                && !m_sessionId.isEmpty()) {
                QJsonObject params;
                params[QStringLiteral("sessionId")] = m_sessionId;
                params[QStringLiteral("modelId")] = change.value;
                const int id = m_nextReqId++;
                if (sendRequest(id, QStringLiteral("session/set_model"), params, ReqKind::SetModel)) {
                    ConfigChange retry = change;
                    retry.fallbackTried = true;
                    m_configChanges.insert(QString::number(id), retry);
                    return;
                }
            }
            if (change.mode) {
                if (m_currentMode == change.value) { m_currentMode = change.previous; emit modesChanged(); }
            } else {
                for (auto &opt : m_configOptions) {
                    if (opt.id == change.id && opt.currentValue == change.value) {
                        opt.currentValue = change.previous;
                    }
                }
                emit configOptionsChanged();
            }
            emit configChangeFailed(change.mode ? QStringLiteral("mode") : change.id,
                                    change.id == QLatin1String("model") ? message : text);
            return;
        }
        }
        return;
    }

    const auto result = msg.value("result").toObject();
    switch (kind) {
    case ReqKind::Initialize:
        handleInitialized(result);
        break;

    case ReqKind::NewSession:
    case ReqKind::ResumeSession:
    case ReqKind::LoadSession: {
        QString id = result.value("sessionId").toString();
        if (id.isEmpty()) {
            // Resume echoes the id under _meta.hermes.sessionProvenance.acpSessionId.
            const auto prov = result.value("_meta").toObject().value("hermes").toObject()
                                  .value("sessionProvenance").toObject();
            id = prov.value("acpSessionId").toString();
        }
        if (id.isEmpty()
            && (kind == ReqKind::ResumeSession || kind == ReqKind::LoadSession)
            && !m_openingSessionId.isEmpty()) {
            // Hermes only restores sessions with source=acp. For a CLI/tui/
            // oneshot row session/resume builds an ephemeral session, then
            // returns neither sessionId nor provenance (no DB row to describe),
            // so the client used to keep the dead id and the agent answered
            // every prompt with stopReason=refusal ("The model declined to
            // answer."). Open a fresh ACP session instead.
            const QString requested = m_openingSessionId;
            bool found = false;
            const QString source = SessionCatalog::sourceForId(
                requested, SessionCatalog::defaultHermesHome(), &found);
            if (found && source != QLatin1String("acp")) {
                m_recreatedFrom = requested;
                m_openingSessionId.clear();
                m_openingNew = true;
                QJsonObject params;
                params["cwd"] = m_sessionCwd;
                params["mcpServers"] = QJsonArray();
                sendRequest(m_nextReqId++, "session/new", params, ReqKind::NewSession);
                break;
            }
        }
        if (id.isEmpty()) id = m_openingSessionId;  // session/load returns no id
        const bool restoring = m_openingRestore;
        m_sessionId = id;
        m_openingSessionId.clear();
        m_openingNew = false;
        m_openingRestore = false;
        m_models.clear();
        m_currentModelId.clear();
        const auto models = result.value("models").toObject().value("availableModels").toArray();
        for (const auto &m : models) {
            const QString modelId = m.toObject().value("modelId").toString();
            if (!modelId.isEmpty()) m_models.append(modelId);
        }
        m_currentModelId = result.value("models").toObject().value("currentModelId").toString();
        parseSessionConfig(result);
        // session/resume and session/load often carry no configOptions (nor,
        // for some agents, the model catalogue). Re-apply what this client
        // last saw for the same session so a reconnected tab keeps its pickers.
        restoreSessionConfig(m_sessionId);
        synthesizeModelConfigOption();
        if (!m_configOptions.isEmpty() || !m_modes.isEmpty()) rememberSessionConfig();
        m_sessionReady = !m_sessionId.isEmpty();
        if (!m_sessionReady) {
            emit sessionFailed(tr("Hermes did not return a session id."));
            break;
        }
        m_restoreSessionId.clear();
        m_restoreCwd.clear();
        emit ready();
        if (restoring) emit sessionRestored(m_sessionId);
        if (!m_recreatedFrom.isEmpty()) {
            const QString old = m_recreatedFrom;
            m_recreatedFrom.clear();
            emit sessionRecreated(old);
        }
        break;
    }

    case ReqKind::ListSessions: {
        QString cursor;
        m_listedSessions += SessionCatalog::parseListResult(result, &cursor);
        if (!cursor.isEmpty() && m_listedSessions.size() < 500)
            requestSessionPage(cursor);
        else
            finishSessionList();
        break;
    }

    case ReqKind::Prompt:
        if (key == QString::number(m_promptReqId)) finishTurn(result);
        break;

    case ReqKind::QuietPrompt:
        if (key == QString::number(m_quietReqId)) finishQuiet(true);
        break;

    case ReqKind::SetConfigOption: {
        const ConfigChange change = m_configChanges.take(key);
        // The spec says the reply carries the full option state; some Hermes
        // versions reply with an empty list, so only an actual list replaces
        // ours (the optimistic value already stands).
        const QJsonValue opts = result.contains("configOptions")
            ? result.value("configOptions") : result.value("config_options");
        if (opts.isArray() && !opts.toArray().isEmpty()) parseConfigOptions(opts.toArray());
        if (!isRemote() && change.id != QLatin1String("model"))
            ConfigHistory::instance().snapshot(QStringLiteral("%1: %2 -> %3")
                                                   .arg(change.id, change.previous, change.value), true);
        emit configChangeSucceeded(change.id);
        break;
    }
    case ReqKind::SetModel: {
        const ConfigChange change = m_configChanges.take(key);
        const QJsonValue opts = result.contains("configOptions")
            ? result.value("configOptions") : result.value("config_options");
        if (opts.isArray() && !opts.toArray().isEmpty()) parseConfigOptions(opts.toArray());
        const QString modelId = change.id.isEmpty() ? QStringLiteral("model") : change.id;
        // session/set_model is session-only (never rewrites config.yaml): no
        // bogus config-history commit for a tab's model switch.
        emit configChangeSucceeded(modelId);
        break;
    }
    case ReqKind::SetMode: {
        const ConfigChange change = m_configChanges.take(key);
        if (!isRemote())
            ConfigHistory::instance().snapshot(QStringLiteral("mode: %1 -> %2")
                                                   .arg(change.previous, change.value), true);
        break;
    }
    case ReqKind::ForkSession: {
        QString child = result.value("sessionId").toString();
        if (child.isEmpty()) child = result.value("session_id").toString();
        const QString parent = m_forkParentId;
        m_forkParentId.clear();
        if (child.isEmpty()) emit forkFailed(tr("Hermes didn't return the new session's id."));
        else emit sessionForked(child, parent);
        break;
    }
    }
}

void AcpClient::handleInitialized(const QJsonObject &result) {
    // Negotiate from what the agent says, not from what we expect: a newer
    // Hermes may answer with a newer protocol version, extra capabilities or
    // fields; an older one may omit some. Unknown keys are kept but unused.
    const QString previousVersion = m_agentVersion;
    m_agentProtocol = result.value("protocolVersion").toInt();
    const QJsonObject info = result.value("agentInfo").toObject();
    m_agentName = info.value("name").toString();
    m_agentVersion = info.value("version").toString();
    m_agentCaps = result.value("agentCapabilities").toObject();
    m_authMethods.clear();
    for (const auto &v : result.value("authMethods").toArray()) {
        const QJsonObject a = v.toObject();
        AuthMethod method{a.value("id").toString(), a.value("name").toString(),
                          a.value("description").toString(), a.value("type").toString(), {}};
        for (const auto &arg : a.value("args").toArray()) method.args.append(arg.toString());
        if (!method.id.isEmpty()) m_authMethods.append(method);
    }

    m_connected = true;
    m_restartAttempt = 0;
    if (!previousVersion.isEmpty() && !m_agentVersion.isEmpty() && previousVersion != m_agentVersion) {
        emit agentVersionChanged(previousVersion, m_agentVersion);
    }
    emit connected();

    if (!m_restoreSessionId.isEmpty() && m_connected) {
        openSession(m_restoreSessionId, m_restoreCwd, true);
    }
}

void AcpClient::handleUpdate(const QJsonObject &params) {
    // Drop updates for a session that isn't (or is no longer) ours, e.g.
    // late chunks from a turn that was cancelled by switching sessions.
    const QString sid = params.value("sessionId").toString();
    if (!sid.isEmpty() && sid != m_sessionId && sid != m_openingSessionId
        && !(m_openingNew && m_sessionId.isEmpty())) {
        return;
    }
    const QJsonObject update = params.value("update").toObject();
    const QString kind = update.value("sessionUpdate").toString();

    // While a hidden command runs, its reply is captured instead of shown;
    // anything else it might stream (thoughts, tool calls) is dropped.
    // An urgent steer runs beside the active turn: capture its reply, but keep
    // streaming the main turn's text to the conversation.
    const bool quiet = m_quietReqId >= 0;
    if (kind == "agent_message_chunk") {
        const QJsonObject content = update.value("content").toObject();
        const QString text = content.value("text").toString();
        if (quiet) m_quietOutput += text;
        if (!text.isEmpty() && (!quiet || m_promptReqId >= 0)) emit messageChunk(text);
        if (!quiet) {
            for (const AcpImageBlock &img : imageBlocksOfContent(content))
                emit messageImage(img.data, img.mimeType);
        }
    } else if (kind == "agent_thought_chunk") {
        if (!quiet) emit thoughtChunk(update.value("content").toObject().value("text").toString());
    } else if (kind == "user_message_chunk") {
        if (!quiet) emit userMessageChunk(update.value("content").toObject().value("text").toString());
    } else if (quiet && (kind == "tool_call" || kind == "tool_call_update")) {
        return;
    } else if (kind == "config_option_update" || kind == "config_options_update") {
        const QJsonValue opts = update.contains("configOptions")
            ? update.value("configOptions") : update.value("config_options");
        if (opts.isArray()) parseConfigOptions(opts.toArray());
    } else if (kind == "current_mode_update") {
        const QString mode = update.value("currentModeId").toString(update.value("modeId").toString());
        if (!mode.isEmpty() && mode != m_currentMode) { m_currentMode = mode; emit modesChanged(); }
    } else if (kind == "usage_update") {
        m_contextUsed = static_cast<int>(qMin<qint64>(toInt64(update.value("used")), INT_MAX));
        m_contextSize = static_cast<int>(qMin<qint64>(toInt64(update.value("size")), INT_MAX));
        emit contextUsage(m_contextUsed, m_contextSize);
    } else if (kind == "session_info_update") {
        const QString title = update.value("title").toString();
        if (!title.isEmpty()) emit sessionTitle(title);
    } else if (kind == "tool_call" || kind == "tool_call_update") {
        const QString toolId = update.value("toolCallId").toString();
        const QString title = update.value("title").toString();
        const QString toolKind = update.value("kind").toString();
        const QString status = update.value("status").toString();
        const QString text = textOfContentBlocks(update.value("content").toArray());
        const QList<AcpImageBlock> images = imageBlocksOfContent(update.value("content").toArray());
        if (kind == "tool_call") {
            emit toolCallStarted(toolId, title, toolKind);
            for (const AcpImageBlock &img : images) emit toolCallImage(toolId, img.data, img.mimeType);
        } else {
            emit toolCallUpdated(toolId, status, text);
            for (const AcpImageBlock &img : images) emit toolCallImage(toolId, img.data, img.mimeType);
        }
    } else if (kind == "available_commands_update" || update.contains("availableCommands")) {
        // Hermes re-sends the full set.
        m_commands.clear();
        for (const auto &c : update.value("availableCommands").toArray()) {
            const auto co = c.toObject();
            SlashCommand sc;
            sc.name = co.value("name").toString();
            sc.description = co.value("description").toString();
            sc.hint = co.value("input").toObject().value("hint").toString();
            if (sc.name.startsWith('/')) sc.name.remove(0, 1);
            if (!sc.name.isEmpty()) m_commands.append(sc);
        }
        emit commandsUpdated();
    }
    // Any other sessionUpdate kind (plan, mode change, user echo, future
    // additions) is ignored on purpose.
}

void AcpClient::finishTurn(const QJsonObject &result) {
    m_busy = false;
    m_promptReqId = -1;
    cancelPendingPermissions(false);
    const QString stopReason = result.value("stopReason").toString();
    qint64 inputTokens = 0, outputTokens = 0;
    if (result.contains("usage")) {
        const QJsonObject usage = result.value("usage").toObject();
        inputTokens = toInt64(usage.value("inputTokens"));
        outputTokens = toInt64(usage.value("outputTokens"));
    }
    emit turnCompleted(stopReason, inputTokens, outputTokens);
    pumpQuietQueue();
}

void AcpClient::failTurn(const QString &message) {
    if (m_promptReqId >= 0) m_pending.remove(QString::number(m_promptReqId));
    m_busy = false;
    m_promptReqId = -1;
    cancelPendingPermissions(false);
    const bool deferred = m_hasDeferredPrompt;
    m_deferredPrompt.clear();
    m_hasDeferredPrompt = false;
    emit turnFailed(message);
    if (!deferred) pumpQuietQueue();
}
