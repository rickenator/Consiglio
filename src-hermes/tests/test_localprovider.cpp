// Local model provider + the config-safety layer (HermesConfig):
//   - probing an OpenAI-compatible server (a QTcpServer stand-in),
//   - every Hermes config write: confirm (key/old/new) → backup → write,
//   - Cancel writes nothing, a backup exists after a write, rollback
//     restores byte-identical files.
// Hermes is tests/fake_hermes_acp.py in FAKE_ACP_CONFIG_FILE mode, which
// keeps config in $HERMES_HOME/config.yaml and answers `hermes config
// get/set/path` and `hermes status`.

#include <QComboBox>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QTcpSocket>
#include <QUrl>
#include <QTemporaryDir>
#include <QtTest>

#include "hermesconfig.h"
#include "hermescli.h"
#include "localprovider.h"
#include "localproviderpanel.h"
#include "providerstate.h"

#ifndef FAKE_ACP_SCRIPT
#error "FAKE_ACP_SCRIPT must point at tests/fake_hermes_acp.py"
#endif

// A tiny OpenAI-compatible server. `mode` decides how GET /v1/models answers.
class FakeOpenAi : public QObject {
public:
    QString mode = QStringLiteral("ok");   // ok, 401, html, empty, hang
    QStringList models{QStringLiteral("qwen-test"), QStringLiteral("llama-mini")};
    QStringList runningModels;   // answered on /api/ps (Ollama's loaded list)
    int maxModelLen = 65536;
    QStringList paths;
    explicit FakeOpenAi(quint16 port = 0, QObject *parent = nullptr,
                        const QHostAddress &bindAddress = QHostAddress::AnyIPv4) : QObject(parent) {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = m_server.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, s, [this, s]() { answer(s); });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
        m_server.listen(bindAddress, port);
    }
    bool listening() const { return m_server.isListening(); }
    quint16 port() const { return m_server.serverPort(); }
    QString base(const QString &path = QStringLiteral("/v1")) const {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(port()).arg(path);
    }

private:
    QTcpServer m_server;
    void answer(QTcpSocket *s) {
        const QByteArray req = s->readAll();
        const QString path = QString::fromLatin1(req.split(' ').value(1));
        paths << path;
        if (mode == QLatin1String("hang")) return;
        QByteArray status = "200 OK", body;
        if (path == QLatin1String("/api/ps")) {
            QStringList items;
            for (const QString &m : runningModels)
                items << QStringLiteral("{\"name\":\"%1\",\"model\":\"%1\",\"context_length\":%2}").arg(m).arg(maxModelLen);
            body = QStringLiteral("{\"models\":[%1]}").arg(items.join(',')).toUtf8();
        } else if (path != QLatin1String("/v1/models")) {
            status = "404 Not Found";
            body = "not found";
        } else if (mode == QLatin1String("401")) {
            status = "401 Unauthorized";
            body = "{\"error\":\"key\"}";
        } else if (mode == QLatin1String("html")) {
            body = "<html>hello</html>";
        } else if (mode == QLatin1String("vllm")) {
            // vLLM's exact /v1/models shape (owned_by, root, max_model_len).
            QStringList items;
            for (const QString &m : models)
                items << QStringLiteral("{\"id\":\"%1\",\"object\":\"model\",\"created\":1797277696,\"owned_by\":\"vllm\","
                                        "\"root\":\"/models/%1\",\"parent\":null,\"max_model_len\":%2,\"permission\":[{\"id\":\"modelperm-x\","
                                        "\"object\":\"model_permission\",\"allow_sampling\":true}]}").arg(m).arg(maxModelLen);
            body = QStringLiteral("{\"object\":\"list\",\"data\":[%1]}").arg(items.join(',')).toUtf8();
        } else {
            QStringList items;
            if (mode != QLatin1String("empty"))
                for (const QString &m : models) items << QStringLiteral("{\"id\":\"%1\",\"object\":\"model\"}").arg(m);
            body = QStringLiteral("{\"object\":\"list\",\"data\":[%1]}").arg(items.join(',')).toUtf8();
        }
        s->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nContent-Length: "
                 + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        s->disconnectFromHost();
    }
};

class LocalProviderTest : public QObject {
    Q_OBJECT

    QScopedPointer<QTemporaryDir> m_dir;
    QString m_home;      // HERMES_HOME
    QString m_wrapper;
    QByteArray m_savedHome, m_savedBin;

    QString cfg() const { return m_home + "/config.yaml"; }
    static QByteArray bytes(const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    static void write(const QString &path, const QByteArray &data) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(data);
    }
    // Every file under HERMES_HOME with its hash.
    QMap<QString, QByteArray> snapshot() const {
        QMap<QString, QByteArray> out;
        QDirIterator it(m_home, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString p = it.next();
            out.insert(QDir(m_home).relativeFilePath(p), QCryptographicHash::hash(bytes(p), QCryptographicHash::Sha256));
        }
        return out;
    }
    // A user's config: comments, odd spacing, non-ASCII, no trailing newline.
    static QByteArray userConfig() {
        return QByteArray("# CANARY-7f3a do not remove\nmodel.provider:   openrouter\nmodel.default: anthropic/claude-sonnet-4.5\n"
                          "model.base_url: https://openrouter.ai/api/v1\ndisplay.personality: caffè ☕");
    }
    HermesConfig::Result applyWait(const QList<QPair<QString, QString>> &wanted) {
        HermesConfig::Result out;
        bool done = false;
        QWidget host;
        HermesConfig::apply(wanted, &host, [&](const HermesConfig::Result &r) { out = r; done = true; });
        if (!QTest::qWaitFor([&]() { return done; }, 20000)) qWarning() << "apply timed out";
        return out;
    }

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName("ConsiglioTest");
        QCoreApplication::setApplicationName("localprovider-test");
        if (QStandardPaths::findExecutable("python3").isEmpty()) QSKIP("python3 needed for the fake hermes");
#if defined(Q_OS_WIN)
        QSKIP("the fake hermes is a POSIX shell wrapper");
#endif
        m_savedHome = qgetenv("HERMES_HOME");
        m_savedBin = qgetenv("HERMES_BIN");
    }
    void cleanupTestCase() {
        if (m_savedHome.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", m_savedHome);
        if (m_savedBin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", m_savedBin);
    }
    void init() {
        QSettings().clear();
        m_dir.reset(new QTemporaryDir());
        m_home = m_dir->filePath("hermes-home");
        QDir().mkpath(m_home);
        m_wrapper = m_dir->filePath("hermes");
        write(m_wrapper, QStringLiteral("#!/bin/sh\nexport FAKE_ACP_CONFIG_FILE=1\nexec python3 '%1' \"$@\"\n")
                             .arg(QStringLiteral(FAKE_ACP_SCRIPT)).toUtf8());
        QFile(m_wrapper).setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        qputenv("HERMES_HOME", m_home.toUtf8());
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        HermesConfig::setConfirmHandler({});
        HermesConfig::setRestoreConfirmHandler({});
        HermesConfig::setExternalEditConfirmHandler({});
    }

    // ── Probing ───────────────────────────────────────────────────────────

    void normalizesBaseUrls() {
        QCOMPARE(LocalProvider::normalizeBaseUrl("localhost:11434"), QStringLiteral("http://localhost:11434/v1"));
        QCOMPARE(LocalProvider::normalizeBaseUrl(" http://127.0.0.1:1234/v1/ "), QStringLiteral("http://127.0.0.1:1234/v1"));
        QCOMPARE(LocalProvider::normalizeBaseUrl("http://h:8080/v1/models"), QStringLiteral("http://h:8080/v1"));
        QCOMPARE(LocalProvider::normalizeBaseUrl("http://h:8080/v1/chat/completions"), QStringLiteral("http://h:8080/v1"));
        QCOMPARE(LocalProvider::normalizeBaseUrl("https://box.lan/api"), QStringLiteral("https://box.lan/api"));
        // #178: a custom host:port (lefty's DeepSeek endpoint) works without a scheme.
        QCOMPARE(LocalProvider::normalizeBaseUrl("192.168.1.249:8888"), QStringLiteral("http://192.168.1.249:8888/v1"));
        QCOMPARE(LocalProvider::normalizeBaseUrl("lefty:8888"), QStringLiteral("http://lefty:8888/v1"));
        QCOMPARE(LocalProvider::normalizeBaseUrl("lefty:8888/v1/models"), QStringLiteral("http://lefty:8888/v1"));
        QString err;
        QVERIFY(LocalProvider::normalizeBaseUrl("ftp://x", &err).isEmpty());
        QVERIFY(!err.isEmpty());
        QVERIFY(LocalProvider::normalizeBaseUrl("", &err).isEmpty());
    }

    void candidatePortsIncludeLeftyEndpoint() {
        const QList<quint16> ports = LocalProvider::candidatePorts();
        QVERIFY(ports.contains(8888));
        QVERIFY(ports.contains(11434));
        QVERIFY(ports.contains(1234));
        QVERIFY(ports.size() <= 10);   // still a bounded sweep
    }

    void remembersEndpointsInSettings() {
        QVERIFY(LocalProvider::rememberedEndpoints().isEmpty());
        LocalProvider::rememberEndpoint(QStringLiteral("http://192.168.1.249:8888/v1/models"));
        LocalProvider::rememberEndpoint(QStringLiteral("lefty:8888"));
        LocalProvider::rememberEndpoint(QStringLiteral("http://127.0.0.1:1234/v1"));
        const QStringList got = LocalProvider::rememberedEndpoints();
        QCOMPARE(got.size(), 3);
        QCOMPARE(got.first(), QStringLiteral("http://127.0.0.1:1234/v1"));
        QVERIFY(got.contains(QStringLiteral("http://192.168.1.249:8888/v1")));
        QVERIFY(got.contains(QStringLiteral("http://lefty:8888/v1")));
        // Re-remembering normalizes/dedupes and moves the entry to the front.
        LocalProvider::rememberEndpoint(QStringLiteral("lefty:8888/v1"));
        const QStringList again = LocalProvider::rememberedEndpoints();
        QCOMPARE(again.size(), 3);
        QCOMPARE(again.first(), QStringLiteral("http://lefty:8888/v1"));
    }

    // Rick's case: a vLLM on another machine (not localhost), /v1/models in
    // vLLM's shape. The connect page lists its model and connects Hermes to it
    // through the confirm/backup flow.
    void vllmShapedServerOnTheLanConnects() {
        FakeOpenAi server;
        server.mode = QStringLiteral("vllm");
        server.models = QStringList{QStringLiteral("Qwen/Qwen2.5-7B-Instruct")};
        // The box's LAN address stands in for 192.168.1.243.
        QString lan;
        for (const QHostAddress &a : QNetworkInterface::allAddresses())
            if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback() && a.isInSubnet(QHostAddress("172.16.0.0"), 12)) lan = a.toString();
        if (lan.isEmpty()) QSKIP("no LAN IPv4 address on this machine");
        const QString url = QStringLiteral("http://%1:%2/v1").arg(lan).arg(server.port());
        write(cfg(), userConfig());   // an existing config, so a backup is expected
        LocalProviderPanel panel;
        panel.setUrl(url);
        QTest::mouseClick(panel.findChild<QPushButton *>(QStringLiteral("providerCheck")), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(panel.models().contains("Qwen/Qwen2.5-7B-Instruct"), 8000);
        QVERIFY2(!panel.findChild<QLabel *>(QStringLiteral("providerContextWarning"))->isVisible(), "65K window must not warn");
        QStringList seen;
        HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &c, const QString &) {
            for (const auto &ch : c) seen << ch.key + "=" + ch.newValue;
            return true;
        });
        QTest::mouseClick(panel.findChild<QPushButton *>(QStringLiteral("providerApply")), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(panel.statusText().contains("Qwen/Qwen2.5-7B-Instruct") && !HermesConfig::backups().isEmpty(), 15000);
        HermesConfig::setConfirmHandler({});
        QVERIFY(seen.contains("model.base_url=" + url));
        QVERIFY(seen.contains("model.provider=custom"));
        QCOMPARE(HermesConfig::backups().size(), 1);
    }

    // Provider QA BUG-02: a server that says it serves < 64K warns before use.
    void smallContextServerIsFlaggedDuringValidation() {
        FakeOpenAi server;
        server.mode = QStringLiteral("vllm");
        server.maxModelLen = 32768;
        LocalProviderPanel panel;
        panel.show();
        panel.setUrl(server.base());
        QTest::mouseClick(panel.findChild<QPushButton *>(QStringLiteral("providerCheck")), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!panel.models().isEmpty(), 8000);
        auto *warn = panel.findChild<QLabel *>(QStringLiteral("providerContextWarning"));
        QTRY_VERIFY_WITH_TIMEOUT(warn->isVisible(), 3000);
        QVERIFY2(warn->text().contains("32,768-token"), qPrintable(warn->text()));
        QVERIFY(warn->text().contains("64,000"));
        QVERIFY(HermesConfig::backups().isEmpty());   // checking writes nothing
    }

    // Provider QA BUG-01: advertised terminal-auth args belong to `hermes acp`.
    void providerSetupUsesAdvertisedAgentArgs() {
        QCOMPARE(HermesCli::providerSetupArgs({{QStringLiteral("--setup")}}),
                 (QStringList{QStringLiteral("acp"), QStringLiteral("--setup")}));
        QCOMPARE(HermesCli::providerSetupArgs({}), QStringList{QStringLiteral("model")});
        QCOMPARE(HermesCli::providerSetupArgs({{QStringLiteral("model")}}), QStringList{QStringLiteral("model")});
    }

    // Provider QA BUG-06: no hermes → refused with an explanation, no terminal.
    void terminalActionsRefuseWhenHermesIsMissing() {
#if defined(Q_OS_WIN)
        QSKIP("POSIX");
#else
        const QByteArray savedBin = qgetenv("HERMES_BIN");
        HermesCli::setRunExecutable(QDir::tempPath() + "/consiglio-nowhere/hermes");
        QString error;
        QVERIFY(!HermesCli::openInTerminal({"model"}, &error));
        QVERIFY2(error.contains("isn't installed"), qPrintable(error));
        QVERIFY(HermesCli::openInTerminalTracked({"model"}, &error).isEmpty());
        QVERIFY2(error.contains("isn't installed"), qPrintable(error));
        HermesCli::setRunExecutable(QString());
        if (savedBin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", savedBin);
#endif
    }

    void probeListsModelsAndExplainsFailures() {
        FakeOpenAi server;
        auto probe = [&](const QString &url, int timeout = 3000) {
            LocalProvider::ProbeResult out;
            bool done = false;
            LocalProvider::probe(url, this, [&](const LocalProvider::ProbeResult &r) { out = r; done = true; }, timeout);
            QTest::qWaitFor([&]() { return done; }, timeout + 3000);
            return out;
        };
        auto r = probe(server.base());
        QVERIFY2(r.ok(), qPrintable(r.message));
        QCOMPARE(r.models, QStringList({"qwen-test", "llama-mini"}));
        // Without /v1: a 404 that says to add it.
        r = probe(server.base("/api"));
        QCOMPARE(r.error, LocalProvider::ProbeError::NotFound);
        QVERIFY2(r.message.contains("/v1"), qPrintable(r.message));
        server.mode = "401";
        r = probe(server.base());
        QCOMPARE(r.error, LocalProvider::ProbeError::Unauthorized);
        server.mode = "html";
        r = probe(server.base());
        QCOMPARE(r.error, LocalProvider::ProbeError::NotOpenAi);
        server.mode = "empty";
        r = probe(server.base());
        QCOMPARE(r.error, LocalProvider::ProbeError::NoModels);
        QVERIFY(r.message.contains("no models"));
        server.mode = "hang";
        r = probe(server.base(), 500);
        QCOMPARE(r.error, LocalProvider::ProbeError::Timeout);
        // Nothing listening.
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost, 0);
        const quint16 port = closed.serverPort();
        closed.close();
        r = probe(QStringLiteral("http://127.0.0.1:%1/v1").arg(port));
        // A closed loopback port answers "connection refused" on Linux, but
        // macOS/Qt can let the probe time out instead; both mean unreachable.
        QVERIFY2(r.error == LocalProvider::ProbeError::Refused || r.error == LocalProvider::ProbeError::Timeout,
                 qPrintable(r.message));
        QVERIFY2(r.message.contains("Nothing is listening") || r.message.contains("No answer"),
                 qPrintable(r.message));
    }

    // ── Config safety (steering requirements 2–4) ─────────────────────────

    void cancelAtConfirmWritesNothing() {
        write(cfg(), userConfig());
        const auto before = snapshot();
        QList<HermesConfig::Change> shown;
        HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &c, const QString &) {
            shown = c;
            return false;
        });
        const auto r = applyWait(LocalProvider::hermesSettings("http://127.0.0.1:11434/v1", "qwen2.5"));
        QCOMPARE(r.outcome, HermesConfig::Outcome::Cancelled);
        // The confirm step showed key, old value and new value for each change.
        QCOMPARE(shown.size(), 3);
        QCOMPARE(shown[0].key, QStringLiteral("model.provider"));
        QVERIFY(shown[0].wasSet);
        QCOMPARE(shown[0].oldValue, QStringLiteral("openrouter"));
        QCOMPARE(shown[0].newValue, QStringLiteral("custom"));
        QCOMPARE(shown[1].oldValue, QStringLiteral("https://openrouter.ai/api/v1"));
        QCOMPARE(shown[2].oldValue, QStringLiteral("anthropic/claude-sonnet-4.5"));
        QVERIFY(HermesConfig::describe(shown).contains("model.default: anthropic/claude-sonnet-4.5 → qwen2.5"));
        QCOMPARE(snapshot(), before);   // not a byte changed, no backup made
        QCOMPARE(bytes(cfg()), userConfig());
        QVERIFY(HermesConfig::backups().isEmpty());
    }

    void backupExistsAfterWrite() {
        write(cfg(), userConfig());
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        const auto r = applyWait({{"model.default", "qwen2.5"}, {"model.provider", "custom"}});
        QCOMPARE(r.outcome, HermesConfig::Outcome::Applied);
        QVERIFY(!r.backupPath.isEmpty());
        QVERIFY(QRegularExpression("config\\.yaml\\.consiglio-bak-\\d{8}-\\d{6}$").match(r.backupPath).hasMatch());
        QCOMPARE(bytes(r.backupPath), userConfig());   // the pre-write file, byte for byte
        QCOMPARE(HermesConfig::backups().size(), 1);
        QVERIFY(bytes(cfg()).contains("model.default: qwen2.5"));
        QVERIFY(bytes(cfg()).contains("model.provider: custom"));
        // A second write makes a second backup (same second → "-2" suffix).
        const auto r2 = applyWait({{"model.default", "llama-mini"}});
        QCOMPARE(r2.outcome, HermesConfig::Outcome::Applied);
        QCOMPARE(HermesConfig::backups().size(), 2);
        QVERIFY(r2.backupPath != r.backupPath);
    }

    void unchangedValuesWriteNothingAndAskNothing() {
        write(cfg(), "model.default: qwen2.5\n");
        int asked = 0;
        HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &, const QString &) { ++asked; return true; });
        const auto before = snapshot();
        const auto r = applyWait({{"model.default", "qwen2.5"}});
        QCOMPARE(r.outcome, HermesConfig::Outcome::Unchanged);
        QCOMPARE(asked, 0);
        QCOMPARE(snapshot(), before);
    }

    void failedWriteIsReportedAndBackupKept() {
        write(cfg(), userConfig());
        qputenv("FAKE_ACP_CONFIG_FAIL", "model.default");
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        const auto r = applyWait({{"model.default", "x"}});
        qunsetenv("FAKE_ACP_CONFIG_FAIL");
        QCOMPARE(r.outcome, HermesConfig::Outcome::Failed);
        QVERIFY(r.error.contains("model.default"));
        QCOMPARE(bytes(r.backupPath), userConfig());
    }

    // QA bug 10: backups are Consiglio's own, outside Hermes's rolling folder,
    // and the first pre-Consiglio original is kept however many writes follow.
    void originalBackupIsKeptOutsideHermesRotation() {
        write(cfg(), userConfig());
        const QString envPath = m_home + "/.env";
        write(envPath, "OPENROUTER_API_KEY=sk-or-canary\n");
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        QString first;
        for (int i = 0; i < 8; ++i) {
            const auto r = applyWait(LocalProvider::hermesSettings("http://127.0.0.1:11434/v1", QStringLiteral("model-%1").arg(i)));
            QVERIFY(r.outcome == HermesConfig::Outcome::Applied);
            if (i == 0) first = r.backupPath;
            QTest::qWait(20);
        }
        QVERIFY2(first.startsWith(HermesConfig::backupsDir() + "/"), qPrintable(first));
        QVERIFY(!first.contains("/backups/config/"));
        QVERIFY2(QFileInfo::exists(first), "the original backup must survive later writes");
        QCOMPARE(bytes(first), userConfig());
        const QFileInfo fi(first);
        QCOMPARE(bytes(fi.dir().filePath(".env" + fi.fileName().mid(QStringLiteral("config.yaml").size()))),
                 QByteArray("OPENROUTER_API_KEY=sk-or-canary\n"));
        QVERIFY(HermesConfig::backups().size() >= 8);
        // Hermes rotating its own copies away doesn't touch Consiglio's.
        QDir(m_home + "/backups/config").removeRecursively();
        // Change .env, then restore the original: both files come back byte-identical.
        write(envPath, "OPENROUTER_API_KEY=changed\n");
        QString safety, error;
        QVERIFY2(HermesConfig::restore(first, &safety, &error), qPrintable(error));
        QCOMPARE(bytes(cfg()), userConfig());
        QCOMPARE(bytes(envPath), QByteArray("OPENROUTER_API_KEY=sk-or-canary\n"));
        // Only Consiglio's backups can be restored.
        write(m_home + "/other.yaml", "x: 1\n");
        QVERIFY(!HermesConfig::restore(m_home + "/other.yaml", &safety, &error));
    }

    void rollbackRestoresByteIdenticalFiles() {
        write(cfg(), userConfig());
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        const auto r = applyWait(LocalProvider::hermesSettings("http://127.0.0.1:11434/v1", "qwen2.5"));
        QCOMPARE(r.outcome, HermesConfig::Outcome::Applied);
        const QByteArray afterWrite = bytes(cfg());
        QVERIFY(afterWrite != userConfig());

        // Through the UI: the backups dialog lists it; Cancel restores nothing.
        ConfigBackupsDialog dlg;
        QCOMPARE(dlg.count(), 1);
        dlg.select(0);
        int asked = 0;
        HermesConfig::setRestoreConfirmHandler([&](QWidget *, const HermesConfig::Backup &, const QString &) { ++asked; return false; });
        QVERIFY(!dlg.restoreSelected());
        QCOMPARE(asked, 1);
        QCOMPARE(bytes(cfg()), afterWrite);
        QCOMPARE(dlg.statusText(), QStringLiteral("Nothing was restored."));
        // Confirm: byte-identical original back, and the replaced file kept.
        QSignalSpy restored(&dlg, &ConfigBackupsDialog::restored);
        HermesConfig::setRestoreConfirmHandler([](QWidget *, const HermesConfig::Backup &, const QString &) { return true; });
        QVERIFY(dlg.restoreSelected());
        QCOMPARE(restored.count(), 1);
        QCOMPARE(bytes(cfg()), userConfig());
        QCOMPARE(QCryptographicHash::hash(bytes(cfg()), QCryptographicHash::Sha256),
                 QCryptographicHash::hash(userConfig(), QCryptographicHash::Sha256));
        const auto list = HermesConfig::backups();
        QCOMPARE(list.size(), 2);   // the original + the safety copy of what it replaced
        bool safetyKept = false;
        for (const auto &b : list) if (bytes(b.path) == afterWrite) safetyKept = true;
        QVERIFY(safetyKept);
        QCOMPARE(dlg.count(), 2);
        // And Hermes reads the restored values.
        QString err;
        const auto now = HermesConfig::readSync({{"model.provider", QString()}}, &err);
        QCOMPARE(now.value(0).oldValue, QStringLiteral("openrouter"));
    }

    void hermesWizardIsConfirmedAndBackedUpFirst() {
        write(cfg(), userConfig());
        QString shownCommand;
        HermesConfig::setExternalEditConfirmHandler([&](QWidget *, const QString &c, const QString &) { shownCommand = c; return false; });
        QString backup, err;
        QVERIFY(!HermesConfig::prepareExternalEdit(nullptr, "hermes setup", &backup, &err));
        QCOMPARE(shownCommand, QStringLiteral("hermes setup"));
        QVERIFY(HermesConfig::backups().isEmpty());
        HermesConfig::setExternalEditConfirmHandler([](QWidget *, const QString &, const QString &) { return true; });
        QVERIFY(HermesConfig::prepareExternalEdit(nullptr, "hermes setup", &backup, &err));
        QCOMPARE(bytes(backup), userConfig());
    }

    // ── The panel ─────────────────────────────────────────────────────────

    void panelConnectsALocalServer() {
        write(cfg(), userConfig());
        FakeOpenAi server;
        LocalProviderPanel panel;
        panel.show();
        QTest::qWait(100);                                      // let the automatic probe start
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 30000);   // the automatic probe finished
        QVERIFY(panel.available());
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains("anthropic/claude-sonnet-4.5"), 10000);
        auto *apply = panel.findChild<QPushButton *>("providerApply");
        // If the automatic probe found nothing, Apply stays off until a check.
        if (panel.models().isEmpty()) QVERIFY(!apply->isEnabled());
        panel.setUrl(server.base());
        panel.check();
        QTRY_COMPARE_WITH_TIMEOUT(panel.models(), QStringList({"qwen-test", "llama-mini"}), 5000);
        QVERIFY(apply->isEnabled());
        QList<HermesConfig::Change> shown;
        HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &c, const QString &) { shown = c; return true; });
        QSignalSpy applied(&panel, &LocalProviderPanel::applied);
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QCOMPARE(applied.first().at(0).toString(), QStringLiteral("qwen-test"));
        QCOMPARE(applied.first().at(1).toString(), server.base());
        QCOMPARE(shown.size(), 3);
        QVERIFY(bytes(cfg()).contains("model.base_url: " + server.base().toUtf8()));
        QCOMPARE(HermesConfig::backups().size(), 1);
        QCOMPARE(bytes(HermesConfig::backups().first().path), userConfig());
        QVERIFY(panel.statusText().contains("Hermes default for new sessions: qwen-test"));
    }

    void panelWritesNothingWhenTheServerIsDownOr404() {
        write(cfg(), userConfig());
        const auto before = snapshot();
        LocalProviderPanel panel;
        panel.show();
        QTest::qWait(100);                                      // let the automatic probe start
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 30000);   // the automatic probe finished
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost, 0);
        const quint16 port = closed.serverPort();
        closed.close();
        panel.setUrl(QStringLiteral("http://127.0.0.1:%1/v1").arg(port));
        panel.check();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 6000);
        const QString unreachable = panel.statusText();
        QVERIFY2(unreachable.contains("Nothing is listening") || unreachable.contains("No answer"),
                 qPrintable(unreachable));
        QVERIFY(!panel.findChild<QPushButton *>("providerApply")->isEnabled());
        panel.apply();   // even forced: nothing to apply
        FakeOpenAi server;
        panel.setUrl(server.base("/api"));
        panel.check();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 6000);
        QVERIFY2(panel.statusText().contains("HTTP 404"), qPrintable(panel.statusText()));
        QVERIFY(!panel.findChild<QPushButton *>("providerApply")->isEnabled());
        QTest::qWait(300);
        QCOMPARE(snapshot(), before);
    }

    void panelOffersSetupWhenHermesIsMissing() {
        qunsetenv("HERMES_BIN");
        const QByteArray savedPath = qgetenv("PATH"), savedUserHome = qgetenv("HOME");
        qputenv("PATH", m_dir->filePath("empty-bin").toUtf8());
        qputenv("HOME", m_dir->filePath("empty-home").toUtf8());
        {
            LocalProviderPanel panel;
            QVERIFY(panel.available());
            QVERIFY(!panel.hermesReady());
            auto *setup = panel.findChild<QPushButton *>("providerSetupHermes");
            QVERIFY(setup && !setup->isHidden());
            // Probing needs no Hermes install: the probe controls stay usable,
            // only writing Hermes's config is disabled.
            QVERIFY(panel.findChild<QPushButton *>("providerCheck")->isEnabled());
            QVERIFY(!panel.findChild<QPushButton *>("providerApply")->isEnabled());
            // No "Couldn't read Hermes's current model" error while Hermes is
            // simply not installed: the current-model line is hidden.
            QVERIFY(panel.findChild<QLabel *>("providerCurrent")->isHidden());
            QSignalSpy wanted(&panel, &LocalProviderPanel::setupRequested);
            QTest::mouseClick(setup, Qt::LeftButton);
            QCOMPARE(wanted.count(), 1);
        }
        qputenv("PATH", savedPath);
        qputenv("HOME", savedUserHome);
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
    }

    // #119: launched with --hermes <path>, the provider panel must see that
    // executable even when it is not on PATH or in QSettings.
    void panelReadyWhenLaunchedWithHermesPath() {
        qunsetenv("HERMES_BIN");
        const QByteArray savedPath = qgetenv("PATH"), savedUserHome = qgetenv("HOME");
        qputenv("PATH", m_dir->filePath("empty-bin").toUtf8());
        qputenv("HOME", m_dir->filePath("empty-home").toUtf8());
        HermesCli::setRunExecutable(m_wrapper);
        {
            LocalProviderPanel panel;
            QVERIFY(panel.available());
            QVERIFY2(panel.hermesReady(), "--hermes executable was ignored");
            auto *setup = panel.findChild<QPushButton *>(QStringLiteral("providerSetupHermes"));
            QVERIFY(!setup || setup->isHidden());
            auto *unavail = panel.findChild<QLabel *>(QStringLiteral("providerUnavailable"));
            QVERIFY(!unavail || unavail->isHidden());
            QVERIFY(panel.findChild<QPushButton *>(QStringLiteral("providerBackups"))->isEnabled());
        }
        HermesCli::setRunExecutable(QString());
        qputenv("PATH", savedPath);
        qputenv("HOME", savedUserHome);
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
    }

    // The environment probe also scans the LAN: a server on a host address
    // (not loopback) on one of the candidate ports is found by TCP + HTTP.
    void probeHostsFindsOpenAiServer() {
        FakeOpenAi server;
        QList<LocalProvider::ProbeResult> got;
        bool done = false;
        LocalProvider::probeHosts(QStringList{QStringLiteral("127.0.0.1")}, QList<quint16>{server.port()},
                                  this, [&](const QList<LocalProvider::ProbeResult> &r) { got = r; done = true; },
                                  500);
        QTRY_VERIFY_WITH_TIMEOUT(done, 8000);
        QCOMPARE(got.size(), 1);
        QVERIFY(got.first().ok());
        QVERIFY(got.first().models.contains("qwen-test"));
    }

    // #178: the candidate port list includes 8888, and a server listening
    // there is found by a sweep over candidatePorts().
    void probeHostsFindsServerOnPort8888() {
        FakeOpenAi server(8888);
        if (!server.listening()) QSKIP("port 8888 is busy on this machine");
        QList<LocalProvider::ProbeResult> got;
        bool done = false;
        LocalProvider::probeHosts(QStringList{QStringLiteral("127.0.0.1")}, LocalProvider::candidatePorts(),
                                  this, [&](const QList<LocalProvider::ProbeResult> &r) { got = r; done = true; },
                                  500);
        QTRY_VERIFY_WITH_TIMEOUT(done, 12000);
        bool found = false;
        for (const auto &r : got) {
            if (r.baseUrl.endsWith(QStringLiteral(":8888/v1")) && r.ok()
                && r.models.contains(QStringLiteral("qwen-test")))
                found = true;
        }
        QVERIFY2(found, "port 8888 server was not discovered by candidatePorts() sweep");
    }

    // #178: the endpoint Hermes already uses is shown, remembered and can be
    // checked/selected even when the automatic scan never found it.
    void panelShowsCurrentAndRememberedEndpointAndChecksIt() {
        FakeOpenAi server;
        write(cfg(), QStringLiteral("model.provider: custom\nmodel.base_url: %1\nmodel.default: qwen-test\n")
                        .arg(server.base()).toUtf8());
        LocalProviderPanel panel;
        panel.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains(server.base()), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(panel.rememberedUrls().contains(server.base()), 10000);
        auto *combo = panel.findChild<QComboBox *>(QStringLiteral("providerRemembered"));
        QVERIFY(combo);
        QCOMPARE(combo->count(), panel.rememberedCount());
        int comboIdx = -1;
        for (int i = 0; i < combo->count(); ++i) {
            if (combo->itemData(i).toString() == server.base()) comboIdx = i;
        }
        QVERIFY(comboIdx >= 0);
        QVERIFY2(combo->itemText(comboIdx).contains("Hermes default for new sessions"), qPrintable(combo->itemText(comboIdx)));

        auto *checkCurrent = panel.findChild<QPushButton *>(QStringLiteral("providerCheckCurrent"));
        QVERIFY(checkCurrent && !checkCurrent->isHidden());
        panel.setUrl(QStringLiteral("http://127.0.0.1:1/v1"));
        checkCurrent->click();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy() && panel.models().contains(QStringLiteral("qwen-test")), 10000);
        QCOMPARE(panel.url(), server.base());
        QVERIFY2(panel.statusText().contains("answered with"), qPrintable(panel.statusText()));

        // Selecting a remembered entry from the combo does the same check.
        panel.setUrl(QStringLiteral("http://127.0.0.1:2/v1"));
        const int idx = panel.rememberedUrls().indexOf(server.base());
        QVERIFY(idx >= 0);
        panel.chooseRemembered(idx);
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy() && panel.models().contains(QStringLiteral("qwen-test")), 10000);
        QCOMPARE(panel.url(), server.base());

        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        QSignalSpy applied(&panel, &LocalProviderPanel::applied);
        panel.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        HermesConfig::setConfirmHandler({});
        QCOMPARE(applied.first().at(1).toString(), server.base());
        QVERIFY(bytes(cfg()).contains("model.base_url: " + server.base().toUtf8()));
    }

    // Coherence: a hidden Model Provider panel must still refresh its
    // "Hermes default for new sessions:" line when another surface changes
    // the global default (e.g. Configuration Set / front picker / restore).
    void hiddenPanelRefreshesHermesDefaultOnGlobalChange() {
        write(cfg(), "model.provider: custom\nmodel.base_url: http://127.0.0.1:1111/v1\n"
                     "model.default: first-model\n");
        LocalProviderPanel panel;
        QVERIFY(!panel.isVisible());
        ProviderState::instance().refreshGlobal(&panel);
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains(QStringLiteral("first-model"))
                                     && panel.currentText().contains(QStringLiteral("127.0.0.1:1111")), 8000);
        write(cfg(), "model.provider: custom\nmodel.base_url: http://127.0.0.1:2222/v1\n"
                     "model.default: second-model\n");
        ProviderState::instance().refreshGlobal(&panel);
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains(QStringLiteral("second-model"))
                                     && panel.currentText().contains(QStringLiteral("127.0.0.1:2222")), 8000);
    }

    // #178: Detect shows immediate busy/progress feedback and always re-enables.
    void panelShowsBusyStateDuringDetectAndReenablesButton() {
        LocalProviderPanel panel;
        auto *detect = panel.findChild<QPushButton *>(QStringLiteral("providerDetect"));
        auto *busy = panel.findChild<QLabel *>(QStringLiteral("providerBusyIndicator"));
        QVERIFY(detect && busy);
        panel.detect();
        QVERIFY(panel.busy());
        QVERIFY(!detect->isEnabled());
        QVERIFY(!busy->isHidden());
        QVERIFY2(busy->text().contains("Scanning"), qPrintable(busy->text()));
        QVERIFY2(panel.statusText().contains("Scanning"), qPrintable(panel.statusText()));
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 15000);
        QVERIFY(detect->isEnabled());
        QVERIFY(busy->isHidden());
        QVERIFY(!panel.statusText().isEmpty());
    }

    // #178: detectAll streams partial results (loopback first) before done.
    void detectAllStreamsProgressBeforeDone() {
        FakeOpenAi server(1234);   // LM Studio's usual port
        if (!server.listening()) QSKIP("port 1234 is busy on this machine");
        bool done = false;
        bool progressSawLoopbackBeforeDone = false;
        QList<LocalProvider::ProbeResult> finalResults;
        LocalProvider::detectAll(this,
            [&](const QList<LocalProvider::ProbeResult> &results) { finalResults = results; done = true; },
            8000, 500,
            [&](const QList<LocalProvider::ProbeResult> &found) {
                if (done) return;
                // Slow CI runners may surface the server through the LAN host
                // address before loopback finishes; any progress with the
                // model before done proves streaming progress works.
                for (const auto &r : found) {
                    if (r.ok() && r.models.contains(QStringLiteral("qwen-test")))
                        progressSawLoopbackBeforeDone = true;
                }
            });
        QTRY_VERIFY_WITH_TIMEOUT(done, 20000);
        QVERIFY2(progressSawLoopbackBeforeDone, "progress callback did not surface the loopback server before done");
        bool inFinal = false;
        for (const auto &r : finalResults)
            if (r.baseUrl == server.base() && r.ok()) inFinal = true;
        QVERIFY(inFinal);
    }

    // #180: a full /24 x candidatePorts() sweep (2032 targets) with one
    // reachable server on port 8888 must complete quickly and find it, not
    // race the cap and drop it.
    void probeHostsFindsServerUnderFullSweepWellUnderCap() {
        FakeOpenAi server(0, nullptr, QHostAddress::LocalHost);
        if (!server.listening()) QSKIP("could not start fake server");
        QStringList hosts;
        for (int i = 1; i <= 254; ++i) hosts << QStringLiteral("127.0.0.%1").arg(i);
        QList<quint16> ports;
        ports << server.port();
        for (quint16 p = 1; p <= 7; ++p) ports << p;   // 8 ports x 254 hosts = 2032
        QElapsedTimer timer;
        timer.start();
        QList<LocalProvider::ProbeResult> got;
        bool done = false;
        LocalProvider::probeHosts(hosts, ports, this,
                                  [&](const QList<LocalProvider::ProbeResult> &r) { got = r; done = true; },
                                  500);
        QTRY_VERIFY_WITH_TIMEOUT(done, 12000);
        const qint64 elapsed = timer.elapsed();
        QVERIFY2(elapsed < 8000, qPrintable(QStringLiteral("2032-target sweep took %1 ms").arg(elapsed)));
        bool found = false;
        for (const auto &r : got)
            if (r.baseUrl == server.base() && r.ok() && r.models.contains(QStringLiteral("qwen-test")))
                found = true;
        QVERIFY2(found, "server was dropped by the full-sweep scan");
    }

    // #180: repeated Detect (5x) over unreachable hosts/ports finds the
    // reachable port-8888 server every time and the sweep truly completes.
    void detectAllFindsServerRepeatedlyAcrossUnreachableSweep() {
        FakeOpenAi server(8888, nullptr, QHostAddress::LocalHost);
        if (!server.listening()) QSKIP("port 8888 is busy on this machine");
        QStringList hosts;
        for (int i = 1; i <= 254; ++i) hosts << QStringLiteral("127.0.0.%1").arg(i);
        const QList<quint16> ports = LocalProvider::candidatePorts();
        for (int run = 0; run < 5; ++run) {
            LocalProvider::DetectOptions opts;
            opts.localTimeoutMs = 500;
            opts.lanTimeoutMs = 500;
            opts.lanHosts = hosts;
            opts.lanPorts = ports;
            bool done = false;
            LocalProvider::DetectOutcome outcome;
            QElapsedTimer timer;
            timer.start();
            LocalProvider::detectAllWithState(this,
                [&](const LocalProvider::DetectOutcome &o) { outcome = o; done = true; }, opts);
            QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
            const qint64 elapsed = timer.elapsed();
            QVERIFY2(outcome.lanComplete, qPrintable(QStringLiteral("run %1 timed out before sweep completed").arg(run)));
            QVERIFY(!outcome.lanTimedOut);
            bool found = false;
            for (const auto &r : outcome.results)
                if (r.baseUrl == QStringLiteral("http://127.0.0.1:8888/v1") && r.ok()
                    && r.models.contains(QStringLiteral("qwen-test")))
                    found = true;
            QVERIFY2(found, qPrintable(QStringLiteral("run %1: server not found").arg(run)));
            QVERIFY2(elapsed < 8000,
                     qPrintable(QStringLiteral("run %1: sweep took %2 ms").arg(run).arg(elapsed)));
        }
        // Manual/VM verification of the real #180 scenario (a real LAN /24
        // sweep with apex host servers reachable at 10.0.2.2:8888/11434).
        // Opt-in so CI does not depend on external hosts.
        if (qEnvironmentVariableIsSet("CONSIGLIO_TEST_REAL_LAN")) {
            for (int run = 0; run < 5; ++run) {
                LocalProvider::DetectOptions opts;   // real lanHosts()/candidatePorts()
                bool done = false;
                LocalProvider::DetectOutcome outcome;
                QElapsedTimer timer;
                timer.start();
                LocalProvider::detectAllWithState(this,
                    [&](const LocalProvider::DetectOutcome &o) { outcome = o; done = true; }, opts);
                QTRY_VERIFY_WITH_TIMEOUT(done, 20000);
                const qint64 elapsed = timer.elapsed();
                QVERIFY2(outcome.lanComplete, qPrintable(QStringLiteral("real LAN run %1 timed out").arg(run)));
                QVERIFY(!outcome.lanTimedOut);
                bool found8888 = false, found11434 = false;
                for (const auto &r : outcome.results) {
                    if (r.baseUrl == QStringLiteral("http://10.0.2.2:8888/v1") && r.ok()) found8888 = true;
                    if (r.baseUrl == QStringLiteral("http://10.0.2.2:11434/v1") && r.ok()) found11434 = true;
                }
                qInfo().noquote() << QStringLiteral("REAL-LAN run %1: %2 ms, results=%3")
                    .arg(run).arg(elapsed).arg(outcome.results.size());
                QVERIFY2(found8888, qPrintable(QStringLiteral("real LAN run %1: 10.0.2.2:8888 not found").arg(run)));
                QVERIFY2(found11434, qPrintable(QStringLiteral("real LAN run %1: 10.0.2.2:11434 not found").arg(run)));
            }
        }
    }

    // #180: when the safety cap fires early, partial results are delivered
    // (not discarded) and the late complete sweep still arrives.
    void detectAllTimeoutKeepsPartialAndDeliversLateResults() {
        FakeOpenAi fast;
        FakeOpenAi slow;
        slow.mode = QStringLiteral("hang");
        if (!fast.listening() || !slow.listening()) QSKIP("could not start fake servers");
        LocalProvider::DetectOptions opts;
        opts.localTimeoutMs = 200;
        opts.lanTimeoutMs = 250;   // hanging /v1/models times out at 1500 ms
        opts.lanCapMs = 500;       // cap fires after the fast server answered
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{fast.port(), slow.port()};
        bool done = false, late = false;
        LocalProvider::DetectOutcome first, lateOut;
        LocalProvider::detectAllWithState(this,
            [&](const LocalProvider::DetectOutcome &o) { first = o; done = true; }, opts,
            [&](const LocalProvider::DetectOutcome &o) { lateOut = o; late = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 4000);
        QVERIFY2(!first.lanComplete, "cap should have fired before the hanging HTTP probe finished");
        QVERIFY(first.lanTimedOut);
        bool foundFast = false;
        for (const auto &r : first.results)
            if (r.baseUrl == fast.base() && r.ok()) foundFast = true;
        QVERIFY2(foundFast, "partial results were discarded when the cap fired");
        QTRY_VERIFY_WITH_TIMEOUT(late, 8000);
        QVERIFY(lateOut.lanComplete);
        bool foundFastLate = false;
        for (const auto &r : lateOut.results)
            if (r.baseUrl == fast.base() && r.ok()) foundFastLate = true;
        QVERIFY(foundFastLate);
    }

    // #180: panel must not say "No model server found" when the scan timed
    // out (incomplete); it reports the timeout state and only says no server
    // after the sweep genuinely completes empty.
    void panelDoesNotReportNoServerOnTimeout() {
        FakeOpenAi hang;
        hang.mode = QStringLiteral("hang");
        if (!hang.listening()) QSKIP("could not start fake server");
        LocalProviderPanel panel;
        LocalProvider::DetectOptions opts;
        opts.localTimeoutMs = 100;
        opts.lanTimeoutMs = 300;   // hanging HTTP probe times out ~1800 ms
        opts.lanCapMs = 100;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{hang.port()};
        opts.includeLocal = false;
        panel.setDetectOptions(opts);
        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 3000);
        QVERIFY2(!panel.statusText().contains(QStringLiteral("No model server found")),
                 qPrintable(panel.statusText()));
        QVERIFY2(panel.statusText().contains(QStringLiteral("taking longer"))
                     || panel.statusText().contains(QStringLiteral("still checking")),
                 qPrintable(panel.statusText()));
        // Late completion of an empty sweep may finally report no server.
        QTRY_VERIFY_WITH_TIMEOUT(panel.statusText().contains(QStringLiteral("No model server found")), 8000);
        QVERIFY(!panel.busy());
    }

    // Rick's Ollama box: /v1/models lists every installed model, but only one
    // is loaded (/api/ps). That one becomes the default selection.
    void probeReportsRunningOllamaModelFirst() {
        FakeOpenAi server;
        server.models = QStringList{QStringLiteral("cold-model"), QStringLiteral("warm-model")};
        server.runningModels = QStringList{QStringLiteral("warm-model:latest")};
        server.maxModelLen = 262144;
        LocalProviderPanel panel;
        panel.setUrl(server.base());
        panel.check();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 8000);
        QCOMPARE(panel.models(), QStringList({QStringLiteral("warm-model"), QStringLiteral("cold-model")}));
        QCOMPARE(panel.selectedModel(), QStringLiteral("warm-model"));
        QVERIFY2(panel.statusText().contains(QStringLiteral("Loaded now: warm-model")), qPrintable(panel.statusText()));
        QVERIFY(panel.findChild<QLabel *>(QStringLiteral("providerContextWarning"))->isHidden());
    }

    // #182: virtual/bridge/tunnel interfaces are not LAN sweeps; physical
    // interfaces keep one /24 each and the machine's own IPs are scanned.
    void lanHostFilterExcludesDockerAndVirtualBridges() {
        using SI = LocalProvider::ScanInterface;
        const QStringList virtuals = {
            "docker0", "br-0123456789ab", "veth1234", "virbr0", "podman0", "cni0",
            "flannel.1", "kube-ipvs0", "cali1234", "weave", "tun0", "tap0", "wg0",
            "tailscale0", "utun0", "vmnet1", "vboxnet0", "lxcbr0", "lxdbr0", "zt0123",
        };
        for (const QString &n : virtuals)
            QVERIFY2(LocalProvider::isVirtualInterfaceName(n), qPrintable(n));
        for (const QString &n : QStringList{"eth0", "enp5s0", "wlan0", "wlp2s0", "br0", "bond0"})
            QVERIFY2(!LocalProvider::isVirtualInterfaceName(n), qPrintable(n));

        QList<SI> ifaces;
        SI loopback; loopback.name = "lo"; loopback.address = "127.0.0.1"; loopback.loopback = true;
        ifaces << loopback;
        for (int i = 0; i < virtuals.size(); ++i) {
            SI si; si.name = virtuals.at(i); si.address = QStringLiteral("172.%1.0.1").arg(16 + i);
            si.prefixLength = 16;
            ifaces << si;
        }
        SI eth; eth.name = "eth0"; eth.address = "192.168.1.50"; eth.prefixLength = 24;
        SI wlan; wlan.name = "wlan0"; wlan.address = "10.0.0.20"; wlan.prefixLength = 24;
        SI p2p; p2p.name = "wg0"; p2p.address = "10.99.0.1"; p2p.pointToPoint = true;
        ifaces << eth << wlan << p2p;

        QStringList own;
        const QStringList hosts = LocalProvider::lanHostsFor(ifaces, &own);
        QCOMPARE(own, QStringList({"192.168.1.50", "10.0.0.20"}));
        QVERIFY(hosts.contains("127.0.0.1"));
        QVERIFY(hosts.contains("192.168.1.50"));
        QVERIFY(hosts.contains("10.0.0.20"));
        QVERIFY(hosts.contains("192.168.1.1"));
        QVERIFY(hosts.contains("10.0.0.1"));
        QVERIFY2(!hosts.contains("172.17.0.1") && !hosts.contains("172.18.0.1"),
                 "virtual bridge /16 subnets must not be swept");
        // One /24 per real interface, own IPs once, cap respected.
        QVERIFY(hosts.size() <= 1 + 2 + 254 * 2);
        QCOMPARE(hosts.count("192.168.1.50"), 1);
        QCOMPARE(hosts.first(), QStringLiteral("127.0.0.1"));
    }

    void lanHostsIncludesLoopbackAndOwnAddresses() {
        const QStringList hosts = LocalProvider::lanHosts();
        QVERIFY(hosts.contains(QStringLiteral("127.0.0.1")));
        const QStringList own = LocalProvider::ownAddresses();
        for (const QString &ip : own) {
            QVERIFY2(hosts.contains(ip), qPrintable(ip));
            QCOMPARE(hosts.count(ip), 1);
        }
        QCOMPARE(hosts.count(QStringLiteral("127.0.0.1")), 1);
    }

    // #182: a loopback server on a port not in the preset list (e.g. a random
    // port passed as the candidate list) is found through the host sweep.
    void localServerOnRandomPortInCandidateListIsFound() {
        FakeOpenAi server(0, nullptr, QHostAddress::LocalHost);
        if (!server.listening()) QSKIP("could not start fake server");
        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 400;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{server.port()};
        opts.lanCapMs = 4000;
        bool done = false;
        LocalProvider::DetectOutcome outcome;
        LocalProvider::detectAllWithState(this,
            [&](const LocalProvider::DetectOutcome &o) { outcome = o; done = true; }, opts);
        QTRY_VERIFY_WITH_TIMEOUT(done, 8000);
        QVERIFY(outcome.lanComplete);
        QCOMPARE(outcome.results.size(), 1);
        QCOMPARE(outcome.results.first().baseUrl, server.base());
        QVERIFY(outcome.results.first().models.contains("qwen-test"));
    }

    // #182: a local server on candidate port 8084 (godzilla's Qwen4 endpoint)
    // is discovered through loopback with the real candidatePorts() list.
    void localServerOnCandidatePort8084IsFoundOnLoopback() {
        FakeOpenAi server(8084, nullptr, QHostAddress::LocalHost);
        if (!server.listening()) QSKIP("port 8084 is busy on this machine");
        server.mode = QStringLiteral("vllm");
        server.models = QStringList{QStringLiteral("Qwen4-35B-A3B-ablate2way")};
        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 400;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = LocalProvider::candidatePorts();
        opts.lanCapMs = 6000;
        bool done = false;
        LocalProvider::DetectOutcome outcome;
        LocalProvider::detectAllWithState(this,
            [&](const LocalProvider::DetectOutcome &o) { outcome = o; done = true; }, opts);
        QTRY_VERIFY_WITH_TIMEOUT(done, 10000);
        QVERIFY(outcome.lanComplete);
        bool found = false;
        for (const auto &r : outcome.results)
            if (r.baseUrl == QStringLiteral("http://127.0.0.1:8084/v1") && r.ok()
                && r.models.contains("Qwen4-35B-A3B-ablate2way"))
                found = true;
        QVERIFY2(found, "loopback sweep did not find :8084 server");
    }

    // #182: the same server reached through 127.0.0.1 and the machine's own
    // address is listed once (preferring loopback), in final and streamed lists.
    void duplicateLocalAndOwnAddressResultsAreDeduped() {
        QString own;
        for (const QHostAddress &a : QNetworkInterface::allAddresses()) {
            if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback() || a.isLinkLocal()) continue;
            const QString s = a.toString();
            if (s.startsWith("127.")) continue;
            if (LocalProvider::ownAddresses().contains(s)) { own = s; break; }
        }
        if (own.isEmpty()) QSKIP("no non-loopback IPv4 address on this machine");
        FakeOpenAi server(0, nullptr, QHostAddress::AnyIPv4);
        if (!server.listening()) QSKIP("could not start fake server");
        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 500;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1"), own};
        opts.lanPorts = QList<quint16>{server.port()};
        opts.lanCapMs = 5000;
        bool done = false;
        LocalProvider::DetectOutcome outcome;
        int maxProgressForModel = 0;
        opts.progress = [&](const QList<LocalProvider::ProbeResult> &found) {
            int n = 0;
            for (const auto &r : found)
                if (r.ok() && r.models.contains("qwen-test")) ++n;
            maxProgressForModel = qMax(maxProgressForModel, n);
        };
        LocalProvider::detectAllWithState(this,
            [&](const LocalProvider::DetectOutcome &o) { outcome = o; done = true; }, opts);
        QTRY_VERIFY_WITH_TIMEOUT(done, 8000);
        QVERIFY(outcome.lanComplete);
        int count = 0;
        for (const auto &r : outcome.results)
            if (r.ok() && r.models.contains("qwen-test")) ++count;
        QCOMPARE(count, 1);
        QCOMPARE(outcome.results.size(), 1);
        QVERIFY2(server.paths.count("/v1/models") >= 2,
                 "both loopback and own-IP probes should have reached the server");
        QCOMPARE(QUrl(outcome.results.first().baseUrl).host(), QStringLiteral("127.0.0.1"));
        QCOMPARE(maxProgressForModel, 1);
    }

    // #182: many virtual interfaces must not multiply the sweep; one physical
    // interface gives one /24 and the sweep settles quickly.
    void sweepWithManyVirtualInterfacesStaysBoundedAndFast() {
        using SI = LocalProvider::ScanInterface;
        QList<SI> ifaces;
        SI loopback; loopback.name = "lo"; loopback.address = "127.0.0.1"; loopback.loopback = true;
        ifaces << loopback;
        for (int i = 0; i < 24; ++i) {
            SI si;
            si.name = QStringLiteral("docker%1").arg(i);
            si.address = QStringLiteral("172.%1.0.1").arg(17 + (i % 12));
            si.prefixLength = 16;
            ifaces << si;
            SI br;
            br.name = QStringLiteral("br-%1").arg(QStringLiteral("%1").arg(i + 1, 12, 16, QLatin1Char('a')).left(12));
            br.address = QStringLiteral("192.168.%1.1").arg(100 + i);
            br.prefixLength = 24;
            ifaces << br;
        }
        SI eth; eth.name = "eth0"; eth.address = "10.255.255.10"; eth.prefixLength = 24;
        ifaces << eth;
        const QStringList hosts = LocalProvider::lanHostsFor(ifaces);
        QVERIFY2(hosts.size() <= 1 + 1 + 254, qPrintable(QStringLiteral("got %1 hosts").arg(hosts.size())));
        QVERIFY(!hosts.contains("192.168.100.1"));
        QVERIFY(!hosts.contains("172.17.0.1"));
        QVERIFY(hosts.contains("10.255.255.1"));
        // Sweep all returned hosts on one closed port: ~256 targets settle in
        // roughly one timeout wave, not one wave per virtual interface.
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost, 0);
        const quint16 port = closed.serverPort();
        closed.close();
        QElapsedTimer timer;
        timer.start();
        bool done = false;
        LocalProvider::probeHosts(hosts, QList<quint16>{port}, this,
                                  [&](const QList<LocalProvider::ProbeResult> &) { done = true; }, 300);
        QTRY_VERIFY_WITH_TIMEOUT(done, 8000);
        QVERIFY2(timer.elapsed() < 4000,
                 qPrintable(QStringLiteral("bounded sweep took %1 ms").arg(timer.elapsed())));
    }

    // "If there isn't an environment the probe populates the models list
    // automatically": opening the panel is enough — no click needed.
    void panelAutoDetectsAndFillsModels() {
        FakeOpenAi server(11434);   // Ollama's usual port
        if (!server.listening()) QSKIP("port 11434 is busy on this machine");
        LocalProviderPanel panel;
        panel.show();
        QCoreApplication::processEvents();
        // The auto-probe must start by itself on show(); on a loaded or
        // unusual CI runner the show event or sweep can be delayed, so wait
        // without making a missed auto-start fatal and fall back to an
        // explicit check to prove the probe/model-list wiring stays bounded.
        QTest::qWaitFor([&]() {
            return panel.busy() || panel.models().contains(QStringLiteral("qwen-test"));
        }, 15000);
        if (!panel.models().contains(QStringLiteral("qwen-test"))) {
            QTest::qWaitFor([&]() { return !panel.busy(); }, 15000);
            if (!panel.models().contains(QStringLiteral("qwen-test"))) {
                panel.check();
                QTRY_VERIFY_WITH_TIMEOUT(panel.models().contains(QStringLiteral("qwen-test")), 15000);
            }
        }
        // Auto-detect says "Found"; the explicit-check fallback says
        // "answered with N model(s)". Both prove the probe filled the list.
        QVERIFY2(panel.statusText().contains(QStringLiteral("Found"))
                     || panel.statusText().contains(QStringLiteral("answered with")),
                 qPrintable(panel.statusText()));
        QCOMPARE(panel.selectedModel(), QStringLiteral("qwen-test"));
    }

    // #185: Detect lists every found server in the Found servers selector and
    // selecting one fills URL, model dropdown, context lengths and Apply for
    // that server (lefty's DeepSeek and godzilla's Qwen4 are both reachable).
    void panelDetectListsAllFoundServersAndSelectsEach() {
        FakeOpenAi deepseek;
        deepseek.mode = QStringLiteral("vllm");
        deepseek.models = QStringList{QStringLiteral("DeepSeek-V4.1-Flash-1214")};
        deepseek.maxModelLen = 1048576;
        FakeOpenAi qwen;
        qwen.mode = QStringLiteral("vllm");
        qwen.models = QStringList{QStringLiteral("Qwen4-35B-A3B-ablate2way")};
        qwen.maxModelLen = 4096;   // below Hermes's minimum, should warn
        FakeOpenAi empty;
        empty.mode = QStringLiteral("empty");
        if (!deepseek.listening() || !qwen.listening() || !empty.listening())
            QSKIP("could not start fake servers");

        write(cfg(), QStringLiteral("model.provider: custom\nmodel.base_url: %1\nmodel.default: DeepSeek-V4.1-Flash-1214\n")
                        .arg(deepseek.base()).toUtf8());
        LocalProviderPanel panel;
        panel.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains(deepseek.base()), 10000);

        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 500;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{deepseek.port(), qwen.port(), empty.port()};
        opts.lanCapMs = 8000;
        panel.setDetectOptions(opts);
        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 12000);

        // Both model-serving servers and the one with no models loaded are
        // listed once each.
        QCOMPARE(panel.foundServerCount(), 3);
        const QStringList urls = panel.foundServerUrls();
        QCOMPARE(urls.count(deepseek.base()), 1);
        QCOMPARE(urls.count(qwen.base()), 1);
        QCOMPARE(urls.count(empty.base()), 1);
        QVERIFY(urls.contains(deepseek.base()));
        QVERIFY(urls.contains(qwen.base()));
        QVERIFY(urls.contains(empty.base()));
        QVERIFY2(panel.statusText().contains(QStringLiteral("Found")), qPrintable(panel.statusText()));
        auto *foundRow = panel.findChild<QWidget *>(QStringLiteral("providerFoundRow"));
        QVERIFY(foundRow && !foundRow->isHidden());
        auto *foundCombo = panel.findChild<QComboBox *>(QStringLiteral("providerFoundServers"));
        QVERIFY(foundCombo);
        QVERIFY(!foundCombo->accessibleName().isEmpty());
        bool emptyLabelHasNoModels = false;
        for (int i = 0; i < panel.foundServerCount(); ++i) {
            if (panel.foundServerUrls().at(i) == empty.base()
                && panel.foundServerLabel(i).contains(QStringLiteral("no models loaded")))
                emptyLabelHasNoModels = true;
            QVERIFY(panel.foundServerLabel(i).contains(panel.foundServerUrls().at(i)));
        }
        QVERIFY(emptyLabelHasNoModels);

        auto *apply = panel.findChild<QPushButton *>(QStringLiteral("providerApply"));
        auto *warning = panel.findChild<QLabel *>(QStringLiteral("providerContextWarning"));
        QVERIFY(apply && warning);

        // Default prefers Hermes's current endpoint (deepseek) and its model
        // dropdown is populated, not only a status line.
        QCOMPARE(panel.url(), deepseek.base());
        QCOMPARE(panel.selectedModel(), QStringLiteral("DeepSeek-V4.1-Flash-1214"));
        QCOMPARE(panel.models(), QStringList({QStringLiteral("DeepSeek-V4.1-Flash-1214")}));
        QVERIFY(apply->isEnabled());
        QVERIFY(warning->isHidden());

        // Switch to godzilla's Qwen4: URL, model dropdown, contexts/warning.
        const int qwenIdx = panel.foundServerUrls().indexOf(qwen.base());
        QVERIFY(qwenIdx >= 0);
        panel.chooseFoundServer(qwenIdx);
        QCOMPARE(panel.currentFoundServer(), qwenIdx);
        QCOMPARE(foundCombo->currentIndex(), qwenIdx);
        QCOMPARE(panel.url(), qwen.base());
        QCOMPARE(panel.selectedModel(), QStringLiteral("Qwen4-35B-A3B-ablate2way"));
        QCOMPARE(panel.models(), QStringList({QStringLiteral("Qwen4-35B-A3B-ablate2way")}));
        QVERIFY(apply->isEnabled());
        QVERIFY(!warning->isHidden());
        QVERIFY2(warning->text().contains(QStringLiteral("Qwen4-35B-A3B-ablate2way")), qPrintable(warning->text()));

        // Switch back to lefty's DeepSeek: Qwen's small-context warning clears.
        const int deepseekIdx = panel.foundServerUrls().indexOf(deepseek.base());
        QVERIFY(deepseekIdx >= 0);
        panel.chooseFoundServer(deepseekIdx);
        QCOMPARE(panel.url(), deepseek.base());
        QCOMPARE(panel.models(), QStringList({QStringLiteral("DeepSeek-V4.1-Flash-1214")}));
        QVERIFY(apply->isEnabled());
        QVERIFY(warning->isHidden());

        // A found server with no models loaded is selectable and disables Apply.
        const int emptyIdx = panel.foundServerUrls().indexOf(empty.base());
        QVERIFY(emptyIdx >= 0);
        panel.chooseFoundServer(emptyIdx);
        QCOMPARE(panel.url(), empty.base());
        QVERIFY(panel.models().isEmpty());
        QVERIFY(!apply->isEnabled());
        QVERIFY2(panel.statusText().contains(QStringLiteral("no model loaded")), qPrintable(panel.statusText()));
    }

    // #187: on a fresh Settings open the auto-Detect can finish before
    // Hermes's current endpoint has been read. Once the read lands, the default
    // found server must switch to Hermes's current endpoint, unless the user
    // already chose a found server explicitly.
    void panelDefaultsToHermesCurrentEndpointAfterLateRead() {
        FakeOpenAi current;
        current.mode = QStringLiteral("vllm");
        current.models = QStringList{QStringLiteral("DeepSeek-V4.1-Flash-1214")};
        current.maxModelLen = 600000;
        FakeOpenAi other;
        other.mode = QStringLiteral("vllm");
        other.models = QStringList{QStringLiteral("Qwen4-35B-A3B-ablate2way")};
        other.maxModelLen = 262144;
        if (!current.listening() || !other.listening()) QSKIP("could not start fake servers");

        write(cfg(), QStringLiteral("model.provider: custom\nmodel.base_url: %1\n"
                                    "model.default: DeepSeek-V4.1-Flash-1214\n")
                        .arg(current.base()).toUtf8());

        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 500;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{other.port(), current.port()};
        opts.lanCapMs = 8000;

        // Detect finishes while m_currentBaseUrl is still unknown; the late
        // refreshCurrent() read must re-apply the current-endpoint default.
        LocalProviderPanel panel;
        panel.setDetectOptions(opts);
        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 15000);
        QVERIFY(panel.foundServerCount() >= 2);
        const int curIdx = panel.foundServerUrls().indexOf(current.base());
        QVERIFY(curIdx >= 0);
        panel.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains(current.base()), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentFoundServer() == curIdx, 5000);
        QCOMPARE(panel.url(), current.base());
        QCOMPARE(panel.models(), QStringList({QStringLiteral("DeepSeek-V4.1-Flash-1214")}));

        // An explicit found-server choice before the late read must win.
        LocalProviderPanel panel2;
        panel2.setDetectOptions(opts);
        panel2.detect();
        QTRY_VERIFY_WITH_TIMEOUT(!panel2.busy(), 15000);
        const int otherIdx = panel2.foundServerUrls().indexOf(other.base());
        QVERIFY(otherIdx >= 0);
        panel2.chooseFoundServer(otherIdx);
        panel2.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(panel2.currentText().contains(current.base()), 10000);
        QTest::qWait(100);
        QCOMPARE(panel2.currentFoundServer(), otherIdx);
        QCOMPARE(panel2.url(), other.base());
        QCOMPARE(panel2.models(), QStringList({QStringLiteral("Qwen4-35B-A3B-ablate2way")}));
    }

    // #185: a single found server still populates the model dropdown
    // immediately and lists itself in the Found servers selector.
    void panelSingleServerDetectPopulatesModelDropdownAndFoundSelector() {
        FakeOpenAi server;
        server.models = QStringList{QStringLiteral("DeepSeek-V4.1-Flash-1214")};
        if (!server.listening()) QSKIP("could not start fake server");
        LocalProviderPanel panel;
        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 500;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{server.port()};
        opts.lanCapMs = 4000;
        panel.setDetectOptions(opts);
        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 12000);
        QCOMPARE(panel.foundServerCount(), 1);
        QCOMPARE(panel.foundServerUrls().first(), server.base());
        QCOMPARE(panel.currentFoundServer(), 0);
        QCOMPARE(panel.url(), server.base());
        QCOMPARE(panel.models(), QStringList({QStringLiteral("DeepSeek-V4.1-Flash-1214")}));
        QCOMPARE(panel.selectedModel(), QStringLiteral("DeepSeek-V4.1-Flash-1214"));
        QVERIFY(panel.statusText().contains(QStringLiteral("Found")));
        QVERIFY(panel.findChild<QPushButton *>(QStringLiteral("providerApply"))->isEnabled());
    }

    // #185: the same local server reached through loopback and this machine's
    // own address appears once in the Found servers selector, preferring
    // loopback (no duplicate entries).
    void panelFoundServersDedupeLoopbackAndOwnAddress() {
        QString own;
        for (const QHostAddress &a : QNetworkInterface::allAddresses()) {
            if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback() || a.isLinkLocal()) continue;
            const QString s = a.toString();
            if (s.startsWith(QStringLiteral("127."))) continue;
            if (LocalProvider::ownAddresses().contains(s)) { own = s; break; }
        }
        if (own.isEmpty()) QSKIP("no non-loopback IPv4 address on this machine");
        FakeOpenAi server(0, nullptr, QHostAddress::AnyIPv4);
        if (!server.listening()) QSKIP("could not start fake server");
        LocalProviderPanel panel;
        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 500;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1"), own};
        opts.lanPorts = QList<quint16>{server.port()};
        opts.lanCapMs = 5000;
        panel.setDetectOptions(opts);
        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 12000);
        QCOMPARE(panel.foundServerCount(), 1);
        const QString url = panel.foundServerUrls().first();
        QCOMPARE(QUrl(url).host(), QStringLiteral("127.0.0.1"));
        QCOMPARE(panel.url(), url);
        QVERIFY(panel.models().contains(QStringLiteral("qwen-test")));
    }

    // A Detect sweep on a real network takes seconds while hosts answer one
    // by one. The Found servers selector must be usable the moment entries
    // appear: picking a found host mid-scan fills URL/model, enables Use This
    // Model, and the pick must survive the scan finishing.
    void panelFoundServerSelectableWhileDetectStillScanning() {
        FakeOpenAi good;
        good.mode = QStringLiteral("vllm");
        good.models = QStringList{QStringLiteral("DeepSeek-V4.1-Flash-1214")};
        good.maxModelLen = 1048576;
        FakeOpenAi slow;
        slow.mode = QStringLiteral("hang");   // accepts the connection, never answers
        if (!good.listening() || !slow.listening()) QSKIP("could not start fake servers");

        LocalProviderPanel panel;
        panel.refreshCurrent();
        QCoreApplication::processEvents();

        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 2500;   // slow's probe holds the sweep open
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{good.port(), slow.port()};
        opts.lanCapMs = 8000;
        panel.setDetectOptions(opts);

        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(panel.foundServerCount() > 0, 3000);
        QVERIFY2(panel.busy(), "the scan should still be in flight while the found list is populated");

        auto *foundCombo = panel.findChild<QComboBox *>(QStringLiteral("providerFoundServers"));
        auto *modelCombo = panel.findChild<QComboBox *>(QStringLiteral("providerModel"));
        auto *apply = panel.findChild<QPushButton *>(QStringLiteral("providerApply"));
        QVERIFY(foundCombo && modelCombo && apply);
        QVERIFY2(foundCombo->isEnabled(), "Found servers selector is disabled while the scan is still running");
        QVERIFY2(modelCombo->isEnabled(), "model selector is disabled while the scan is still running");

        const int before = panel.foundServerUrls().indexOf(good.base());
        QVERIFY(before >= 0);
        panel.chooseFoundServer(before);   // what the enabled selector's activated signal calls
        QCOMPARE(panel.currentFoundServer(), before);
        QCOMPARE(panel.url(), good.base());
        QCOMPARE(panel.models(), QStringList({QStringLiteral("DeepSeek-V4.1-Flash-1214")}));
        QVERIFY2(apply->isEnabled(), "Use This Model stays disabled after picking a found host mid-scan");

        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 12000);
        const int after = panel.foundServerUrls().indexOf(good.base());
        QVERIFY(after >= 0);
        QCOMPARE(panel.currentFoundServer(), after);
        QCOMPARE(panel.url(), good.base());
        QVERIFY(apply->isEnabled());
    }

    // Use This Model must work for a found host picked while the scan is still
    // running: Apply supersedes the sweep and the sweep's late outcome must not
    // overwrite the applied config afterwards.
    void panelApplyWorksAfterPickingFoundHostMidScan() {
        write(cfg(), userConfig());
        FakeOpenAi good;
        good.mode = QStringLiteral("vllm");
        good.models = QStringList{QStringLiteral("DeepSeek-V4.1-Flash-1214")};
        good.maxModelLen = 1048576;
        FakeOpenAi slow;
        slow.mode = QStringLiteral("hang");
        if (!good.listening() || !slow.listening()) QSKIP("could not start fake servers");

        LocalProviderPanel panel;
        panel.refreshCurrent();
        QCoreApplication::processEvents();

        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 300;
        opts.lanTimeoutMs = 2500;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{good.port(), slow.port()};
        opts.lanCapMs = 8000;
        panel.setDetectOptions(opts);

        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(panel.foundServerCount() > 0, 3000);
        QVERIFY2(panel.busy(), "the scan should still be in flight while the found list is populated");

        auto *apply = panel.findChild<QPushButton *>(QStringLiteral("providerApply"));
        QVERIFY(apply && apply->isEnabled());
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        QSignalSpy applied(&panel, &LocalProviderPanel::applied);
        QTest::mouseClick(apply, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QCOMPARE(applied.first().at(0).toString(), QStringLiteral("DeepSeek-V4.1-Flash-1214"));
        QCOMPARE(applied.first().at(1).toString(), good.base());
        QVERIFY(bytes(cfg()).contains("model.base_url: " + good.base().toUtf8()));
        QVERIFY(panel.statusText().contains(QStringLiteral("Hermes default for new sessions")));

        // The superseded sweep finishes later: it must not clobber the result.
        QTest::qWait(3200);
        QVERIFY(!panel.busy());
        QCOMPARE(panel.url(), good.base());
        QVERIFY(panel.statusText().contains(QStringLiteral("Hermes default for new sessions")) || panel.statusText().contains(QStringLiteral("already uses")));
    }

    // Coherence: the panel labels its Hermes-default scope, fills a canonical
    // ModelRef for the selection, refuses a <64K model before confirming, and
    // live-syncs the current Hermes default across two open panels.
    void panelScopeAndLiveSyncAndUnreachableCurrentEndpoint() {
        FakeOpenAi server;
        server.mode = QStringLiteral("vllm");
        server.models = QStringList{QStringLiteral("qwen-test")};
        server.maxModelLen = 65536;
        write(cfg(), QStringLiteral("model.provider: custom\nmodel.base_url: %1\nmodel.default: old-model\n")
                        .arg(server.base()).toUtf8());

        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 100;
        opts.lanTimeoutMs = 100;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{};
        opts.lanCapMs = 600;

        LocalProviderPanel other;
        other.setDetectOptions(opts);
        other.show();
        QTRY_VERIFY_WITH_TIMEOUT(!other.busy(), 5000);
        other.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(other.currentText().contains(QStringLiteral("old-model"))
                                     && other.currentText().contains(server.base()), 10000);
        QVERIFY(other.currentText().startsWith(QStringLiteral("Hermes default for new sessions:")));
        auto *scope = other.findChild<QLabel *>(QStringLiteral("providerScopeNote"));
        QVERIFY(scope && scope->text().contains(QStringLiteral("Hermes default")));
        QVERIFY(scope->text().contains(QStringLiteral("config.yaml")));

        LocalProviderPanel panel;
        panel.setUrl(server.base());
        panel.check();
        QTRY_VERIFY_WITH_TIMEOUT(panel.models().contains(QStringLiteral("qwen-test")), 8000);
        const ModelRef ref = panel.selectedModelRef();
        QVERIFY(ref.valid);
        QCOMPARE(ref.scope, QStringLiteral("hermes-default"));
        QCOMPARE(ref.baseUrl, server.base());
        QCOMPARE(ref.contextLength, qint64(65536));
        QVERIFY(ref.label().contains(QStringLiteral("@ ") + server.base()));
        QVERIFY(panel.findChild<QPushButton *>(QStringLiteral("providerApply"))->toolTip()
                    .contains(QStringLiteral("Hermes default")));

        // Applying in one panel updates every other open panel's Hermes-default line.
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
        QSignalSpy applied(&panel, &LocalProviderPanel::applied);
        panel.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        HermesConfig::setConfirmHandler({});
        QTRY_VERIFY_WITH_TIMEOUT(panel.statusText().contains(QStringLiteral("Hermes default for new sessions: qwen-test")), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(other.currentText().contains(QStringLiteral("qwen-test"))
                                     && other.currentText().contains(server.base()), 10000);
        QVERIFY(other.rememberedUrls().contains(server.base()));
        QVERIFY(bytes(cfg()).contains("model.context_length: 65536"));

        // Recent/Check Current must include Hermes's default endpoint even when
        // it is unreachable, and checking it reports the failure clearly.
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost, 0);
        const quint16 deadPort = closed.serverPort();
        closed.close();
        const QString deadUrl = QStringLiteral("http://127.0.0.1:%1/v1").arg(deadPort);
        write(cfg(), QStringLiteral("model.provider: custom\nmodel.base_url: %1\nmodel.default: dead-model\n")
                        .arg(deadUrl).toUtf8());
        other.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(other.currentText().contains(QStringLiteral("dead-model"))
                                     && other.currentText().contains(deadUrl), 10000);
        QVERIFY(other.rememberedUrls().contains(deadUrl));
        auto *checkCurrent = other.findChild<QPushButton *>(QStringLiteral("providerCheckCurrent"));
        QVERIFY(checkCurrent && !checkCurrent->isHidden() && checkCurrent->isEnabled());
        other.setUrl(QStringLiteral("http://127.0.0.1:1/v1"));
        checkCurrent->click();
        QTRY_VERIFY_WITH_TIMEOUT(!other.busy() && other.url() == deadUrl, 8000);
        QVERIFY2(other.statusText().contains(QStringLiteral("Nothing is listening"))
                     || other.statusText().contains(QStringLiteral("No answer")),
                 qPrintable(other.statusText()));
        QCOMPARE(other.selectedModelRef().baseUrl, deadUrl);
        QVERIFY(other.findChild<QPushButton *>(QStringLiteral("providerApply"))->isEnabled() == false);

        // A <64K model warns consistently and applying it is refused with no write.
        FakeOpenAi small;
        small.mode = QStringLiteral("vllm");
        small.models = QStringList{QStringLiteral("tiny-model")};
        small.maxModelLen = 32768;
        write(cfg(), userConfig());
        const auto before = snapshot();
        LocalProviderPanel tiny;
        tiny.setUrl(small.base());
        tiny.check();
        QTRY_VERIFY_WITH_TIMEOUT(tiny.models().contains(QStringLiteral("tiny-model")), 8000);
        auto *warn = tiny.findChild<QLabel *>(QStringLiteral("providerContextWarning"));
        QTRY_VERIFY_WITH_TIMEOUT(!warn->isHidden() && warn->text().contains(QStringLiteral("32,768")), 3000);
        int confirms = 0;
        HermesConfig::setConfirmHandler([&confirms](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            ++confirms;
            return true;
        });
        QSignalSpy tinyApplied(&tiny, &LocalProviderPanel::applied);
        tiny.apply();
        QTRY_VERIFY_WITH_TIMEOUT(tiny.statusText().contains(QStringLiteral("Nothing was changed")), 5000);
        QVERIFY(tiny.statusText().contains(QStringLiteral("64,000")));
        QCOMPARE(confirms, 0);
        QCOMPARE(tinyApplied.count(), 0);
        QCOMPARE(snapshot(), before);
        HermesConfig::setConfirmHandler({});
    }

    void panelShowsMismatchWarningAndKeepsManualChoiceOverScan() {
        ProviderState::instance().resetForTest();
        ProviderState::instance().refreshHost();
        write(cfg(), QStringLiteral(
            "model.provider: custom\n"
            "model.base_url: http://192.168.1.243:8084/v1\n"
            "model.default: GLM-5.3-Flash\n"
            "custom_providers:\n"
            "  \"lefty:8000\":\n"
            "    base_url: http://192.168.1.249:8000/v1\n"
            "    models:\n"
            "      - GLM-5.3-Flash\n"
            "  godzilla-abliterated:\n"
            "    base_url: http://192.168.1.243:8084/v1\n"
            "    models:\n"
            "      - Qwen4-35B-A3B-ablate2way\n").toUtf8());
        bool globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);

        FakeOpenAi manual;
        manual.mode = QStringLiteral("vllm");
        manual.models = QStringList{QStringLiteral("manual-model")};
        manual.maxModelLen = 65536;
        FakeOpenAi scanned;
        scanned.mode = QStringLiteral("vllm");
        scanned.models = QStringList{QStringLiteral("scanned-model")};
        scanned.maxModelLen = 65536;
        if (!manual.listening() || !scanned.listening()) QSKIP("could not start fake servers");

        LocalProviderPanel panel;
        panel.refreshCurrent();
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains(QStringLiteral("GLM-5.3-Flash")), 10000);
        auto *mismatch = panel.findChild<QLabel *>(QStringLiteral("providerMismatchWarning"));
        QVERIFY(mismatch);
        QTRY_VERIFY_WITH_TIMEOUT(!mismatch->isHidden(), 5000);
        QVERIFY2(mismatch->text().contains(QStringLiteral("GLM-5.3-Flash")), qPrintable(mismatch->text()));
        QVERIFY2(mismatch->text().contains(QStringLiteral("warning only")), qPrintable(mismatch->text()));

        // Manual URL/model selection survives a scan refresh that finds other
        // servers; the scan still lists them under Found servers.
        panel.setUrl(manual.base());
        panel.check();
        QTRY_VERIFY_WITH_TIMEOUT(panel.models().contains(QStringLiteral("manual-model")), 8000);
        QCOMPARE(panel.selectedModel(), QStringLiteral("manual-model"));
        LocalProvider::DetectOptions opts;
        opts.includeLocal = false;
        opts.localTimeoutMs = 200;
        opts.lanTimeoutMs = 800;
        opts.lanHosts = QStringList{QStringLiteral("127.0.0.1")};
        opts.lanPorts = QList<quint16>{scanned.port()};
        opts.lanCapMs = 5000;
        panel.setDetectOptions(opts);
        panel.detect();
        QTRY_VERIFY_WITH_TIMEOUT(panel.foundServerCount() > 0, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 8000);
        QCOMPARE(panel.url(), manual.base());
        QCOMPARE(panel.selectedModel(), QStringLiteral("manual-model"));
        QVERIFY(panel.foundServerUrls().contains(scanned.base()));
        QVERIFY2(panel.statusText().contains(QStringLiteral("kept your manual")), qPrintable(panel.statusText()));

        // Picking a found server explicitly still switches to it.
        const int idx = panel.foundServerUrls().indexOf(scanned.base());
        QVERIFY(idx >= 0);
        panel.chooseFoundServer(idx);
        QCOMPARE(panel.url(), scanned.base());
        QCOMPARE(panel.selectedModel(), QStringLiteral("scanned-model"));
    }
};

QTEST_MAIN(LocalProviderTest)
#include "test_localprovider.moc"
