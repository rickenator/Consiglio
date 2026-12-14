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
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include "hermesconfig.h"
#include "localprovider.h"
#include "localproviderpanel.h"

#ifndef FAKE_ACP_SCRIPT
#error "FAKE_ACP_SCRIPT must point at tests/fake_hermes_acp.py"
#endif

// A tiny OpenAI-compatible server. `mode` decides how GET /v1/models answers.
class FakeOpenAi : public QObject {
public:
    QString mode = QStringLiteral("ok");   // ok, 401, html, empty, hang
    QStringList models{QStringLiteral("qwen-test"), QStringLiteral("llama-mini")};
    QStringList paths;
    explicit FakeOpenAi(QObject *parent = nullptr) : QObject(parent) {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = m_server.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, s, [this, s]() { answer(s); });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
        m_server.listen(QHostAddress::LocalHost, 0);
    }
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
        if (path != QLatin1String("/v1/models")) {
            status = "404 Not Found";
            body = "not found";
        } else if (mode == QLatin1String("401")) {
            status = "401 Unauthorized";
            body = "{\"error\":\"key\"}";
        } else if (mode == QLatin1String("html")) {
            body = "<html>hello</html>";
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
        QString err;
        QVERIFY(LocalProvider::normalizeBaseUrl("ftp://x", &err).isEmpty());
        QVERIFY(!err.isEmpty());
        QVERIFY(LocalProvider::normalizeBaseUrl("", &err).isEmpty());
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
        QCOMPARE(r.error, LocalProvider::ProbeError::Refused);
        QVERIFY(r.message.contains("Nothing is listening"));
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
        QVERIFY(panel.available());
        QTRY_VERIFY_WITH_TIMEOUT(panel.currentText().contains("anthropic/claude-sonnet-4.5"), 10000);
        auto *apply = panel.findChild<QPushButton *>("providerApply");
        QVERIFY(!apply->isEnabled());   // nothing checked yet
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
        QVERIFY(panel.statusText().contains("Hermes now uses qwen-test"));
    }

    void panelWritesNothingWhenTheServerIsDownOr404() {
        write(cfg(), userConfig());
        const auto before = snapshot();
        LocalProviderPanel panel;
        panel.show();
        QTcpServer closed;
        closed.listen(QHostAddress::LocalHost, 0);
        const quint16 port = closed.serverPort();
        closed.close();
        panel.setUrl(QStringLiteral("http://127.0.0.1:%1/v1").arg(port));
        panel.check();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.busy(), 6000);
        QVERIFY2(panel.statusText().contains("Nothing is listening"), qPrintable(panel.statusText()));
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
            QVERIFY(!panel.available());
            auto *setup = panel.findChild<QPushButton *>("providerSetupHermes");
            QVERIFY(setup && !setup->isHidden());
            QVERIFY(!panel.findChild<QPushButton *>("providerCheck")->isEnabled());
            QSignalSpy wanted(&panel, &LocalProviderPanel::setupRequested);
            QTest::mouseClick(setup, Qt::LeftButton);
            QCOMPARE(wanted.count(), 1);
        }
        qputenv("PATH", savedPath);
        qputenv("HOME", savedUserHome);
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
    }
};

QTEST_MAIN(LocalProviderTest)
#include "test_localprovider.moc"
