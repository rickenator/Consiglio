// Versioned configuration history (issue #165): dedicated git repo, startup
// snapshot before any modification, every Hermes/Consiglio write path commits
// with a meaningful message and a visible notice, timestamped fallback when git
// is missing/broken, fail-closed backup gating, restore with confirmation and
// undo snapshot, secrets exclusion, sandbox isolation, and the Settings
// Config Versions page.

#include <QApplication>
#include <QAbstractButton>
#include <QtGlobal>
#include <QComboBox>
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <thread>
#include <vector>

#include "acpclient.h"
#include "appsandbox.h"
#include "confighistory.h"
#include "fontsettings.h"
#include "hermescli.h"
#include "hermesconfig.h"
#include "hostmanager.h"
#include "localprovider.h"
#include "settingsdialog.h"
#include "spellcheck.h"
#include "theme.h"

#ifndef FAKE_ACP_SCRIPT
#error "FAKE_ACP_SCRIPT must point at tests/fake_hermes_acp.py"
#endif

class ConfigHistoryTest : public QObject {
    Q_OBJECT
private:
    QScopedPointer<QTemporaryDir> m_dir;
    QString m_root;
    QByteArray m_savedPath;
    QByteArray m_savedHermesBin;
    QByteArray m_savedHome;

    QString sandboxRoot() const { return m_root + QStringLiteral("/sandbox"); }

    static void setTreeReadOnly(const QString &root) {
        QStringList paths;
        QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) paths << it.next();
        for (const QString &p : paths) {
            QFileInfo fi(p);
            if (fi.isDir()) QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::ExeOwner
                                                     | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                                     | QFileDevice::ReadOther | QFileDevice::ExeOther);
            else QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::ExeOwner
                                         | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                         | QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    static void setTreeWritable(const QString &root) {
        QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QStringList paths;
        QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) paths << it.next();
        for (const QString &p : paths) {
            QFileInfo fi(p);
            if (fi.isDir()) QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            else QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
    }
    static bool isWindows() {
#if defined(Q_OS_WIN)
        return true;
#else
        return false;
#endif
    }
    static QByteArray readAll(const QString &path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return {};
        return f.readAll();
    }
    static bool writeAll(const QString &path, const QByteArray &bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) return false;
        const bool ok = f.write(bytes) == bytes.size();
        f.close();
        return ok;
    }
    QString hermesCfg() const { return ConfigHistory::hermesConfigPath(); }
    QString settingsFile() const { return ConfigHistory::consiglioSettingsPath(); }
    QString repo() const { return ConfigHistory::repoDir(); }
    static QByteArray sampleConfig(const QString &model = QStringLiteral("openrouter/model-a")) {
        return QByteArray("# CANARY-7f3a comment kept\n"
                          "model.provider: openrouter\n"
                          "model.default: ") + model.toUtf8()
            + QByteArray("\nmodel.base_url: https://openrouter.ai/api/v1\ndisplay.personality: caffè ☕");
    }
    void removeConfigFiles() {
        QFile::remove(hermesCfg());
        QFile::remove(settingsFile());
    }
    bool gitPresent() const { return !QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty(); }
    QString writeFakeHermes(const QString &extraEnv = QString()) {
        const QString bin = m_root + QStringLiteral("/bin");
        QDir().mkpath(bin);
        const QString wrapper = bin + QStringLiteral("/hermes");
        const QByteArray body = QStringLiteral(
            "#!/bin/sh\n"
            "export FAKE_ACP_CONFIG_FILE=1 FAKE_ACP_VERSION=0.23.3 FAKE_ACP_FULL_COMMANDS=1 %1\n"
            "exec python3 '%2' \"$@\"\n").arg(extraEnv, QStringLiteral(FAKE_ACP_SCRIPT)).toUtf8();
        writeAll(wrapper, body);
        QFile(wrapper).setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        qputenv("HERMES_BIN", wrapper.toUtf8());
        return wrapper;
    }
    HermesConfig::Result applyWait(const QList<QPair<QString, QString>> &wanted) {
        HermesConfig::Result out;
        bool done = false;
        QWidget host;
        HermesConfig::apply(wanted, &host, [&](const HermesConfig::Result &r) { out = r; done = true; });
        if (!QTest::qWaitFor([&]() { return done; }, 20000)) qWarning() << "apply timed out";
        return out;
    }
    QStringList repoFiles() const {
        QStringList out;
        QDirIterator it(repo(), QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        const QString gitPrefix = QDir::cleanPath(repo() + QStringLiteral("/.git")) + QLatin1Char('/');
        while (it.hasNext()) {
            const QString p = QDir::cleanPath(it.next());
            if (p.startsWith(gitPrefix)) continue;
            out << QDir::cleanPath(QDir(repo()).relativeFilePath(p));
        }
        return out;
    }
    QListWidgetItem *itemForCommit(SettingsDialog *dlg, const QString &fullId) {
        auto *list = dlg->findChild<QListWidget *>(QStringLiteral("configHistoryList"));
        if (!list) return nullptr;
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->data(Qt::UserRole).toString() == fullId) return list->item(i);
        return nullptr;
    }

private slots:
    void initTestCase() {
        m_savedPath = qgetenv("PATH");
        m_savedHermesBin = qgetenv("HERMES_BIN");
        m_savedHome = qgetenv("HOME");
        QCoreApplication::setOrganizationName(QStringLiteral("AnivizaTest"));
        QCoreApplication::setApplicationName(QStringLiteral("ConsiglioConfigHistoryTest"));
        HermesCli::setRunExecutable(QString());
    }
    void cleanupTestCase() {
        qputenv("PATH", m_savedPath);
        if (m_savedHermesBin.isEmpty()) qunsetenv("HERMES_BIN");
        else qputenv("HERMES_BIN", m_savedHermesBin);
        if (m_savedHome.isEmpty()) qunsetenv("HOME");
        else qputenv("HOME", m_savedHome);
        ConfigHistory::clearPathOverrides();
        ConfigHistory::setRestoreConfirmHandler({});
        HermesConfig::setConfirmHandler({});
        HermesConfig::setRestoreConfirmHandler({});
        HermesConfig::setExternalEditConfirmHandler({});
    }
    void init() {
        qputenv("PATH", m_savedPath);
        if (m_savedHermesBin.isEmpty()) qunsetenv("HERMES_BIN");
        else qputenv("HERMES_BIN", m_savedHermesBin);
        m_dir.reset(new QTemporaryDir);
        QVERIFY(m_dir->isValid());
        m_root = m_dir->path();
        QVERIFY(AppSandbox::activate(sandboxRoot()));
        ConfigHistory::clearPathOverrides();
        QSettings().clear();
        QSettings().sync();
        removeConfigFiles();
        ConfigHistory::setRestoreConfirmHandler({});
        HermesConfig::setConfirmHandler({});
        HermesConfig::setRestoreConfirmHandler({});
        HermesConfig::setExternalEditConfirmHandler({});
        qunsetenv("FAKE_ACP_CONFIG_FAIL");
    }

    // ── Startup / repo lifecycle ─────────────────────────────────────────

    void freshHomeNoConfigCreatesNoHistory() {
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);
        const auto r = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(r.outcome, ConfigHistory::Outcome::Unchanged);
        QVERIFY(!ConfigHistory::instance().hasRepo());
        QVERIFY(!QFileInfo::exists(repo()));
        QVERIFY(ConfigHistory::instance().history().isEmpty());
        QVERIFY(ConfigHistory::instance().fallbackSnapshots().isEmpty());
        QCOMPARE(notices.count(), 0);
        const auto s = ConfigHistory::instance().snapshot(QStringLiteral("manual"), false);
        QCOMPARE(s.outcome, ConfigHistory::Outcome::Unchanged);
        QVERIFY(!QFileInfo::exists(repo()));
    }

    void existingConfigInitialCommitBeforeFirstModification() {
        if (!gitPresent()) QSKIP("git is required for versioned history tests");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        const QByteArray settingsBytes("[appearance]\ntheme=dark\n[fonts]\nchat=16\n");
        QVERIFY(writeAll(settingsFile(), settingsBytes));
        const QByteArray original = readAll(hermesCfg());
        QVERIFY(!QFileInfo::exists(repo() + QStringLiteral("/.git")));
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);

        // Startup: existing config with no repo -> initial commit before write.
        const auto r = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(r.outcome, ConfigHistory::Outcome::Committed);
        QVERIFY(!r.commitId.isEmpty());
        QVERIFY(r.files.contains(QStringLiteral("hermes/config.yaml")));
        QVERIFY(r.files.contains(QStringLiteral("consiglio/Consiglio.ini")));
        QVERIFY(notices.count() >= 1);
        QVERIFY(notices.last().at(0).toString().contains(r.commitId));
        QCOMPARE(readAll(hermesCfg()), original);
        QCOMPARE(readAll(settingsFile()), settingsBytes);

        const auto commits = ConfigHistory::instance().history();
        QCOMPARE(commits.size(), 1);
        QVERIFY(commits.first().message.contains(QStringLiteral("Initial configuration snapshot")));
        QCOMPARE(ConfigHistory::instance().fileAt(commits.first().id, QStringLiteral("hermes/config.yaml")).toUtf8(),
                 original);

        // First modification (model provider apply with a fake Hermes) leaves a
        // second commit with the original bytes still intact in the first one.
        if (!isWindows()) {
            writeFakeHermes();
            HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
                return true;
            });
            const auto applied = applyWait(LocalProvider::hermesSettings(QStringLiteral("http://127.0.0.1:11434/v1"),
                                                                         QStringLiteral("qwen-test")));
            QCOMPARE(applied.outcome, HermesConfig::Outcome::Applied);
            QVERIFY(!applied.commitId.isEmpty());
            QVERIFY(applied.historyWarning.isEmpty());
            const auto after = ConfigHistory::instance().history();
            QCOMPARE(after.size(), 2);
            QVERIFY(after.first().message.contains(QStringLiteral("model.default")));
            QVERIFY(after.first().message.contains(QStringLiteral("qwen-test")));
            QVERIFY(after.first().message.contains(QStringLiteral("->")));
            QCOMPARE(ConfigHistory::instance().fileAt(commits.first().id, QStringLiteral("hermes/config.yaml")).toUtf8(),
                     original);
            const QString diff = ConfigHistory::instance().diff(after.first().id);
            QVERIFY(diff.contains(QStringLiteral("model.default")));
            QVERIFY(diff.contains(QStringLiteral("qwen-test")));
            QVERIFY(QFileInfo::exists(repo() + QStringLiteral("/.git")));
        }
    }

    void existingRepoIsReusedAndExternalDriftRecorded() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("one"))));
        auto first = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(first.outcome, ConfigHistory::Outcome::Committed);
        const QByteArray head1 = readAll(repo() + QStringLiteral("/.git/HEAD"));
        const auto again = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(again.outcome, ConfigHistory::Outcome::Unchanged);
        QCOMPARE(ConfigHistory::instance().history().size(), 1);

        // External edit (user edited config.yaml) is captured at next startup
        // using the same repository, not a fresh init.
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("two"))));
        const auto drift = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(drift.outcome, ConfigHistory::Outcome::Committed);
        QVERIFY(drift.message.contains(QStringLiteral("outside Consiglio")));
        QCOMPARE(ConfigHistory::instance().history().size(), 2);
        QCOMPARE(readAll(repo() + QStringLiteral("/.git/HEAD")), head1);
        QVERIFY(ConfigHistory::instance().hasRepo());
        QVERIFY(QFileInfo(repo() + QStringLiteral("/.git")).isDir());
    }

    // ── Representative config write paths ───────────────────────────────

    void configurationPageWriteProducesCommitMessageAndUiNotice() {
        if (!gitPresent()) QSKIP("git required");
        if (isWindows()) QSKIP("fake hermes is POSIX-only");
        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty()) QSKIP("python3 needed");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        writeFakeHermes();
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return true;
        });
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("config"));
        auto *key = dlg.findChild<QLineEdit *>(QStringLiteral("configSetKey"));
        auto *val = dlg.findChild<QLineEdit *>(QStringLiteral("configSetValue"));
        auto *apply = dlg.findChild<QPushButton *>(QStringLiteral("configSetApply"));
        auto *result = dlg.findChild<QLabel *>(QStringLiteral("configSetResult"));
        QVERIFY(key && val && apply && result);
        key->setText(QStringLiteral("display.personality"));
        val->setText(QStringLiteral("pirate"));
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(readAll(hermesCfg()).contains("display.personality: pirate"), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!notices.isEmpty(), 5000);
        const auto commits = ConfigHistory::instance().history();
        QVERIFY(commits.size() >= 2);
        QVERIFY(commits.first().message.contains(QStringLiteral("display.personality")));
        QVERIFY(commits.first().message.contains(QStringLiteral("pirate")));
        QTRY_VERIFY_WITH_TIMEOUT(result->text().contains(QStringLiteral("Config version")), 5000);
        QVERIFY(result->text().contains(commits.first().shortId));
        dlg.close();
    }

    void acpConfigOptionAndApprovalsProduceCommitsAndNotices() {
        if (!gitPresent()) QSKIP("git required");
        if (isWindows()) QSKIP("fake hermes is POSIX-only");
        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty()) QSKIP("python3 needed");
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("fake/model"))));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        const QString wrapper = writeFakeHermes(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1"));
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);

        AcpClient client;
        QSignalSpy connected(&client, &AcpClient::connected);
        QSignalSpy ready(&client, &AcpClient::ready);
        QSignalSpy succeeded(&client, &AcpClient::configChangeSucceeded);
        QSignalSpy quiet(&client, &AcpClient::quietCommandFinished);
        QVERIFY(client.launch(wrapper));
        QTRY_VERIFY_WITH_TIMEOUT(connected.count() >= 1, 15000);
        QVERIFY(client.newSession(m_root));
        QTRY_VERIFY_WITH_TIMEOUT(ready.count() >= 1, 15000);

        // A session-only model switch must not create a bogus ConfigHistory
        // commit (config.yaml is never rewritten by a session model switch).
        const int commitsBeforeModel = ConfigHistory::instance().history().size();
        QVERIFY(client.setConfigOption(QStringLiteral("model"), QStringLiteral("fake/large")));
        QTRY_VERIFY_WITH_TIMEOUT(succeeded.count() >= 1, 10000);
        auto commits = ConfigHistory::instance().history();
        QCOMPARE(commits.size(), commitsBeforeModel);

        // A non-model ACP config option path still records a commit.
        QVERIFY(client.setConfigOption(QStringLiteral("edit_approval_policy"), QStringLiteral("workspace_session")));
        QTRY_VERIFY_WITH_TIMEOUT(succeeded.count() >= 2, 10000);
        commits = ConfigHistory::instance().history();
        QVERIFY(!commits.isEmpty());
        QVERIFY2(commits.first().message.contains(QStringLiteral("edit_approval_policy:")),
                 qPrintable(commits.first().message));
        QVERIFY(commits.first().message.contains(QStringLiteral("ask")));
        QVERIFY(commits.first().message.contains(QStringLiteral("workspace_session")));

        // /approvals quiet command path.
        const int token = client.runQuietCommand(QStringLiteral("/approvals manual"));
        QVERIFY(token != 0);
        QTRY_VERIFY_WITH_TIMEOUT(quiet.count() >= 1, 10000);
        commits = ConfigHistory::instance().history();
        QVERIFY2(commits.first().message.contains(QStringLiteral("/approvals")), qPrintable(commits.first().message));
        QVERIFY(commits.first().message.contains(QStringLiteral("manual")));
        bool sawNoticeWithHash = false;
        for (int i = 0; i < notices.count(); ++i)
            if (notices.at(i).at(0).toString().contains(commits.first().shortId)) sawNoticeWithHash = true;
        QVERIFY(sawNoticeWithHash);
        client.shutdown();
    }

    void consiglioSettingsChangeCreatesCommit() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);

        FontSettings fonts;
        fonts.setChatPx(19);
        auto commits = ConfigHistory::instance().history();
        QVERIFY(commits.size() >= 2);
        QVERIFY2(commits.first().message.contains(QStringLiteral("Consiglio settings")),
                 qPrintable(commits.first().message));
        QVERIFY(commits.first().message.contains(QStringLiteral("fonts/chat")));
        QVERIFY(commits.first().message.contains(QStringLiteral("19")));
        QVERIFY(readAll(settingsFile()).contains("chat=19"));
        const QString inRepo = ConfigHistory::instance().fileAt(commits.first().id,
                                                                QStringLiteral("consiglio/Consiglio.ini"));
        QVERIFY(inRepo.contains(QStringLiteral("chat=19")));
        QVERIFY(ConfigHistory::instance().diff(commits.first().id).contains(QStringLiteral("chat=19")));
        QVERIFY(notices.count() >= 1);

        // Theme change is another meaningful QSettings write.
        Theme::instance().setMode(Theme::Mode::Dark);
        commits = ConfigHistory::instance().history();
        QVERIFY(commits.first().message.contains(QStringLiteral("appearance/theme")));
        QVERIFY(commits.first().message.contains(QStringLiteral("dark")));
        Theme::instance().setMode(Theme::Mode::System);
    }

    // ── Restore flow ────────────────────────────────────────────────────

    void restoreFlowCancelConfirmUndoSnapshotAndHistoryRecord() {
        if (!gitPresent()) QSKIP("git required");
        const QByteArray originalCfg = sampleConfig(QStringLiteral("original"));
        const QByteArray originalSettings("[appearance]\ntheme=light\n");
        QVERIFY(writeAll(hermesCfg(), originalCfg));
        QVERIFY(writeAll(settingsFile(), originalSettings));
        const auto init = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(init.outcome, ConfigHistory::Outcome::Committed);
        QByteArray initialCommit;
        {
            const auto cs = ConfigHistory::instance().history();
            QVERIFY(!cs.isEmpty());
            initialCommit = cs.last().id.toUtf8();
        }
        // A later change.
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("changed"))));
        QVERIFY(writeAll(settingsFile(), QByteArray("[appearance]\ntheme=dark\n")));
        const auto second = ConfigHistory::instance().snapshot(QStringLiteral("model.default: original -> changed"));
        QCOMPARE(second.outcome, ConfigHistory::Outcome::Committed);
        QCOMPARE(ConfigHistory::instance().history().size(), 2);

        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        QVERIFY(dlg.configHistoryCount() >= 2);
        QListWidgetItem *target = itemForCommit(&dlg, QString::fromUtf8(initialCommit));
        QVERIFY2(target, "initial commit not listed in Config Versions page");
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("configHistoryList"));
        list->setCurrentItem(target);
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.configHistoryDiffText().isEmpty(), 3000);
        QVERIFY(dlg.configHistoryDiffText().contains(QStringLiteral("Original")) ||
                dlg.configHistoryDiffText().contains(QStringLiteral("Initial configuration snapshot")) ||
                dlg.configHistoryDiffText().contains(QStringLiteral("CANARY-7f3a")));
        auto *restoreBtn = dlg.findChild<QPushButton *>(QStringLiteral("configHistoryRestore"));
        QVERIFY(restoreBtn && restoreBtn->isEnabled());

        // Cancel writes nothing.
        int asked = 0;
        ConfigHistory::setRestoreConfirmHandler([&](QWidget *, const ConfigHistory::Commit &) { ++asked; return false; });
        QVERIFY(!dlg.restoreSelectedConfigHistory());
        QCOMPARE(asked, 1);
        QCOMPARE(readAll(hermesCfg()), sampleConfig(QStringLiteral("changed")));
        QCOMPARE(ConfigHistory::instance().history().size(), 2);
        QCOMPARE(dlg.configHistoryStatus(), QStringLiteral("Nothing was restored."));

        // Confirm: snapshots current, restores byte-exact historical files,
        // records a new commit, refreshes the list, emits notices.
        QSignalSpy restored(&dlg, &SettingsDialog::configRestored);
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);
        ConfigHistory::Commit seen;
        ConfigHistory::setRestoreConfirmHandler([&](QWidget *, const ConfigHistory::Commit &c) {
            seen = c;
            return true;
        });
        QVERIFY(dlg.restoreSelectedConfigHistory());
        QCOMPARE(restored.count(), 1);
        QCOMPARE(seen.id, QString::fromUtf8(initialCommit));
        QCOMPARE(readAll(hermesCfg()), originalCfg);
        QCOMPARE(readAll(settingsFile()), originalSettings);
        const auto after = ConfigHistory::instance().history();
        QCOMPARE(after.size(), 3);
        QVERIFY2(after.first().message.contains(QStringLiteral("Restored configuration to")),
                 qPrintable(after.first().message));
        QVERIFY(after.first().message.contains(after.last().shortId));
        // The pre-restore state was saved as a commit too, so the restore is undoable.
        const QString preRestoreCommit = after.at(1).id;
        QCOMPARE(ConfigHistory::instance().fileAt(preRestoreCommit, QStringLiteral("hermes/config.yaml")).toUtf8(),
                 sampleConfig(QStringLiteral("changed")));
        QVERIFY(!notices.isEmpty());
        QVERIFY(dlg.configHistoryStatus().contains(QStringLiteral("Restored configuration version")));
        QVERIFY(dlg.configHistoryCount() >= 3);
        dlg.close();
    }

    void restoreInvalidMissingAndCorruptRepoFailSafely() {
        if (!gitPresent()) QSKIP("git required");
        const QByteArray bytes = sampleConfig(QStringLiteral("keep"));
        QVERIFY(writeAll(hermesCfg(), bytes));
        const auto init = ConfigHistory::instance().ensureInitialized();
        QVERIFY(init.committed());

        QString error;
        QVERIFY(!ConfigHistory::instance().restore(QStringLiteral("deadbeef"), &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readAll(hermesCfg()), bytes);
        error.clear();
        QVERIFY(!ConfigHistory::instance().restore(QString(), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!ConfigHistory::instance().commitExists(QStringLiteral("deadbeef")));
        QVERIFY(ConfigHistory::instance().diff(QStringLiteral("nope"), &error).isEmpty());
        QVERIFY(!error.isEmpty());

        // Corrupt the repository: ensureInitialized falls back safely, history
        // reports the damage, restore refuses and bytes stay intact.
        QDir(repo() + QStringLiteral("/.git")).removeRecursively();
        QDir().mkpath(repo() + QStringLiteral("/.git"));
        writeAll(repo() + QStringLiteral("/.git/HEAD"), "garbage not a git dir\n");
        const auto r = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(r.outcome, ConfigHistory::Outcome::Fallback);
        QVERIFY(r.warning.contains(QStringLiteral("damaged")) || r.warning.contains(QStringLiteral("repository")));
        QVERIFY(QFileInfo::exists(r.snapshotPath + QStringLiteral("/hermes/config.yaml")));
        QCOMPARE(readAll(r.snapshotPath + QStringLiteral("/hermes/config.yaml")), bytes);

        const auto history = ConfigHistory::instance().history(&error);
        QVERIFY(history.isEmpty());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!ConfigHistory::instance().restore(init.fullCommitId, &error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(readAll(hermesCfg()), bytes);
    }

    void restoreBuiltInDialogDefaultsToCancelAndNamesCommit() {
        if (!gitPresent()) QSKIP("git required");
        if (isWindows()) QSKIP("native QMessageBox click under the Windows offscreen plugin crashes QtTest");
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("v1"))));
        const auto c1 = ConfigHistory::instance().ensureInitialized();
        QVERIFY(c1.committed());
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("v2"))));
        const auto c2 = ConfigHistory::instance().snapshot(QStringLiteral("model.default: v1 -> v2"));
        QVERIFY(c2.committed());
        ConfigHistory::setRestoreConfirmHandler({});

        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        const auto commits = ConfigHistory::instance().history();
        QVERIFY(itemForCommit(&dlg, commits.last().id));
        dlg.selectConfigHistory(dlg.configHistoryCount() - 1); // oldest = initial commit

        QString dialogTitle, dialogText, defaultButtonText, clickedText;
        bool sawDialog = false;
        QTimer::singleShot(150, this, [&]() {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            sawDialog = true;
            dialogTitle = box->windowTitle();
            dialogText = box->text();
            if (box->defaultButton()) defaultButtonText = box->defaultButton()->text();
            if (QAbstractButton *b = box->button(QMessageBox::Cancel)) { clickedText = b->text(); b->click(); }
        });
        QVERIFY(!dlg.restoreSelectedConfigHistory());
        QVERIFY2(sawDialog, "built-in restore confirmation dialog did not appear");
        QVERIFY(dialogText.contains(commits.last().shortId));
                QVERIFY(dialogText.contains(QStringLiteral("Are you sure")));
        QVERIFY(dialogText.contains(QStringLiteral("hermes/config.yaml")));
        QVERIFY(defaultButtonText.contains(QStringLiteral("Cancel")) ||
                defaultButtonText.contains(QStringLiteral("Abbrechen")) ||
                defaultButtonText.contains(QStringLiteral("Annuler")) ||
                defaultButtonText.contains(QStringLiteral("Cancelar")));
        QCOMPARE(readAll(hermesCfg()), sampleConfig(QStringLiteral("v2")));
        Q_UNUSED(dialogTitle);
        Q_UNUSED(clickedText);
        dlg.close();
    }

    // ── Git missing / fallback / failure gating ────────────────────────

    void gitMissingUsesTimestampedFallbackWithWarning() {
        if (!gitPresent()) QSKIP("test needs git to remove from PATH");
        if (isWindows()) QSKIP("PATH manipulation is POSIX-only");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        const QString emptyBin = m_root + QStringLiteral("/nogit-bin");
        QDir().mkpath(emptyBin);
        qputenv("PATH", emptyBin.toUtf8());
        QVERIFY(QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty());
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);

        const auto r = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(r.outcome, ConfigHistory::Outcome::Fallback);
        QVERIFY(r.commitId.isEmpty());
        QVERIFY(r.warning.contains(QStringLiteral("git"), Qt::CaseInsensitive));
        QVERIFY(QFileInfo::exists(r.snapshotPath + QStringLiteral("/hermes/config.yaml")));
        QCOMPARE(readAll(r.snapshotPath + QStringLiteral("/hermes/config.yaml")), sampleConfig());
        QVERIFY(!QFileInfo::exists(repo() + QStringLiteral("/.git")));
        bool warned = false;
        for (int i = 0; i < notices.count(); ++i) if (notices.at(i).at(1).toBool()) warned = true;
        QVERIFY(warned);

        // A second write adds another timestamped snapshot (unique folder).
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("fallback-2"))));
        const auto r2 = ConfigHistory::instance().snapshot(QStringLiteral("model.default: a -> fallback-2"));
        QCOMPARE(r2.outcome, ConfigHistory::Outcome::Fallback);
        QVERIFY(r2.snapshotPath != r.snapshotPath);
        QVERIFY(ConfigHistory::instance().fallbackSnapshots().size() >= 2);
        QCOMPARE(readAll(r2.snapshotPath + QStringLiteral("/hermes/config.yaml")),
                 sampleConfig(QStringLiteral("fallback-2")));

        // Settings change also snapshots despite git being unavailable.
        FontSettings fonts;
        fonts.setChatPx(21);
        QVERIFY(ConfigHistory::instance().fallbackSnapshots().size() >= 3);
    }

    void noSilentWriteWhenBackupFailsBlocked() {
        if (!gitPresent()) QSKIP("git required");
        if (isWindows()) QSKIP("permission bits are POSIX-only");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        qputenv("PATH", m_savedPath);
        writeFakeHermes();
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return true;
        });
        // Make the history repo (and fallback snapshot dir) unwritable so no
        // backup can be made before the write.
        QDir(repo() + QStringLiteral("/snapshots")).removeRecursively();
        const auto repoPath = repo();
        setTreeReadOnly(repoPath);
        const QByteArray before = readAll(hermesCfg());
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);
        auto r = applyWait(LocalProvider::hermesSettings(QStringLiteral("http://127.0.0.1:11434/v1"),
                                                         QStringLiteral("blocked-model")));
        QCOMPARE(r.outcome, HermesConfig::Outcome::Failed);
        QVERIFY(!r.error.isEmpty());
        QCOMPARE(readAll(hermesCfg()), before);   // write blocked, never silent
        bool warned = false;
        for (int i = 0; i < notices.count(); ++i) if (notices.at(i).at(1).toBool()) warned = true;
        QVERIFY(warned);

        // Consiglio settings writes are blocked the same way.
        FontSettings fonts;
        const int oldPx = fonts.chatPx();
        fonts.setChatPx(oldPx == 22 ? 23 : 22);
        QCOMPARE(fonts.chatPx(), oldPx);
        QCOMPARE(QSettings().value("fonts/chat", oldPx).toInt(), oldPx);

        setTreeWritable(repoPath);
    }

    // #167: a blocked Consiglio settings write must leave the Settings controls
    // showing the value that is actually applied/persisted, not the attempted one.
    void blockedSettingsWriteRevertsAppearanceControls() {
        if (!gitPresent()) QSKIP("git required");
        if (isWindows()) QSKIP("permission bits are POSIX-only");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        QVERIFY(Theme::instance().setMode(Theme::Mode::System));
        QVERIFY(Theme::instance().setMode(Theme::Mode::Light));
        QVERIFY(Theme::instance().setScale(1.0));
        FontSettings fonts;
        QVERIFY(fonts.setChatPx(18));
        QVERIFY(fonts.setThinkingPx(16));
        QVERIFY(fonts.setToolPx(14));
        QSettings().setValue("hermes/autoRestart", true);
        QSettings().sync();

        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("appearance"));
        dlg.show();
        QTRY_VERIFY_WITH_TIMEOUT(dlg.isVisible(), 3000);
        auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
        auto *light = dlg.findChild<QPushButton *>(QStringLiteral("theme-light"));
        auto *scale = dlg.findChild<QSlider *>(QStringLiteral("interfaceScale"));
        auto *scaleLabel = dlg.findChild<QLabel *>(QStringLiteral("interfaceScaleLabel"));
        auto *chatSpin = dlg.findChild<QSpinBox *>(QStringLiteral("chatPxSpin"));
        auto *autoRestart = dlg.findChild<QCheckBox *>(QStringLiteral("autoRestartCheck"));
        QVERIFY(dark && light && scale && scaleLabel && chatSpin && autoRestart);
        QVERIFY(light->isChecked());
        QVERIFY(!dark->isChecked());
        QCOMPARE(scale->value(), 100);
        QCOMPARE(scaleLabel->text(), QStringLiteral("100%"));
        QCOMPARE(chatSpin->value(), 18);
        QVERIFY(autoRestart->isChecked());
        auto *save = dlg.findChild<QPushButton *>(QStringLiteral("settingsSave"));
        auto *cancel = dlg.findChild<QPushButton *>(QStringLiteral("settingsCancel"));
        auto *dirty = dlg.findChild<QLabel *>(QStringLiteral("settingsDirtyLabel"));
        QVERIFY(save && cancel && dirty);
        QVERIFY(!save->isEnabled());
        QVERIFY(!dlg.isDirty());

        QDir(repo() + QStringLiteral("/snapshots")).removeRecursively();
        const QString repoPath = repo();
        setTreeReadOnly(repoPath);
        const QByteArray before = readAll(settingsFile());
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);
        const int commitsBefore = ConfigHistory::instance().history().size();

        // Staged edits preview live and mark the dialog dirty without writing.
        dark->click();
        QTRY_VERIFY_WITH_TIMEOUT(dark->isChecked() && !light->isChecked(), 3000);
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
        QVERIFY(dlg.isDirty());
        QVERIFY(save->isEnabled());
        QVERIFY(dirty->text().contains(QStringLiteral("Unsaved")));
        QCOMPARE(readAll(settingsFile()), before);

        // Scale and font sizes preview live; Restore Defaults stages defaults.
        scale->setValue(140);
        scale->sliderReleased();
        QCOMPARE(scaleLabel->text(), QStringLiteral("140%"));
        QCOMPARE(Theme::instance().scale(), 1.4);
        chatSpin->setValue(20);
        QCOMPARE(fonts.chatPx(), 20);
        QPushButton *reset = nullptr;
        for (QPushButton *b : dlg.findChildren<QPushButton *>())
            if (b->text() == QStringLiteral("Restore Defaults")) reset = b;
        QVERIFY(reset);
        reset->click();
        QCOMPARE(chatSpin->value(), 16);
        QCOMPARE(scale->value(), 100);
        QCOMPARE(fonts.chatPx(), 16);
        QCOMPARE(Theme::instance().scale(), 1.0);
        QCOMPARE(readAll(settingsFile()), before);
        QVERIFY(dlg.isDirty());

        // The reconnect checkbox is staged too (no write until Save).
        autoRestart->click();
        QVERIFY(!autoRestart->isChecked());
        QCOMPARE(QSettings().value("hermes/autoRestart").toBool(), true);
        QCOMPARE(readAll(settingsFile()), before);

        // Saving while the config-history backup cannot be made is blocked:
        // controls and live preview revert to the persisted state, nothing is written.
        save->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.isDirty(), 3000);
        QVERIFY(dlg.isVisible());
        QVERIFY(!save->isEnabled());
        QVERIFY(light->isChecked() && !dark->isChecked());
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Light);
        QCOMPARE(Theme::instance().scale(), 1.0);
        QCOMPARE(scale->value(), 100);
        QCOMPARE(scaleLabel->text(), QStringLiteral("100%"));
        QCOMPARE(chatSpin->value(), 18);
        QCOMPARE(fonts.chatPx(), 18);
        QVERIFY(autoRestart->isChecked());
        QVERIFY(dirty->text().contains(QStringLiteral("Couldn't save")));
        QCOMPARE(readAll(settingsFile()), before);
        QCOMPARE(ConfigHistory::instance().history().size(), commitsBefore);

        // Other config-history-gated setters report the block and keep state.
        QVERIFY(!fonts.resetToDefaults());
        QCOMPARE(fonts.chatPx(), 18);
        QVERIFY(!HermesCli::setExecutableOverride(m_root + QStringLiteral("/other-hermes")));
        QCOMPARE(HermesCli::executableOverride(), QString());
        QVERIFY(!HostManager::setActiveId(QStringLiteral("missing-host")));
        QCOMPARE(HostManager::activeId(), QStringLiteral("local"));
        QVERIFY(HostManager::addProfile(QStringLiteral("user@example.invalid")).isEmpty());
        QCOMPARE(HostManager::profiles().size(), 1);
        SpellChecker checker;
        const bool spellWasEnabled = checker.isEnabled();
        QVERIFY(!checker.setEnabled(!spellWasEnabled));
        QCOMPARE(checker.isEnabled(), spellWasEnabled);

        bool warned = false;
        for (int i = 0; i < notices.count(); ++i) if (notices.at(i).at(1).toBool()) warned = true;
        QVERIFY(warned);
        QCOMPARE(readAll(settingsFile()), before);

        cancel->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);
        setTreeWritable(repoPath);
    }

    void configVersionsStatusUsesSingularForOneVersion() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        QCOMPARE(ConfigHistory::instance().history().size(), 1);
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        QCOMPARE(dlg.configHistoryCount(), 1);
        QVERIFY2(dlg.configHistoryStatus().contains(QStringLiteral("1 configuration version")),
                 qPrintable(dlg.configHistoryStatus()));
        QVERIFY(!dlg.configHistoryStatus().contains(QStringLiteral("1 configuration versions")));
        dlg.close();
    }

    void readOnlyGitDirFallsBackWithWarningAndCompletesWrite() {
        if (!gitPresent()) QSKIP("git required");
        if (isWindows()) QSKIP("permission bits POSIX-only");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        const QString gitDir = repo() + QStringLiteral("/.git");
        QFile::setPermissions(gitDir, QFileDevice::ReadOwner | QFileDevice::ExeOwner
                                          | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                          | QFileDevice::ReadOther | QFileDevice::ExeOther);
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("fallback-on-ro"))));
        const auto r = ConfigHistory::instance().snapshot(QStringLiteral("model.default: a -> fallback-on-ro"));
        QCOMPARE(r.outcome, ConfigHistory::Outcome::Fallback);
        QVERIFY(r.warning.contains(QStringLiteral("git"), Qt::CaseInsensitive));
        QVERIFY(!r.snapshotPath.isEmpty());
        QCOMPARE(readAll(r.snapshotPath + QStringLiteral("/hermes/config.yaml")),
                 sampleConfig(QStringLiteral("fallback-on-ro")));
        bool warned = false;
        for (int i = 0; i < notices.count(); ++i) if (notices.at(i).at(1).toBool()) warned = true;
        QVERIFY(warned);
        setTreeWritable(gitDir);
    }

    void rapidConcurrentWritesSerializeCleanly() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        const int n = 6;
        std::vector<ConfigHistory::Outcome> outcomes(n, ConfigHistory::Outcome::Failed);
        std::vector<std::thread> threads;
        for (int i = 0; i < n; ++i) {
            threads.emplace_back([&, i]() {
                const auto r = ConfigHistory::instance().snapshot(
                    QStringLiteral("concurrent write %1").arg(i), true);
                outcomes[static_cast<size_t>(i)] = r.outcome;
            });
        }
        for (auto &t : threads) t.join();
        for (const auto o : outcomes) QCOMPARE(o, ConfigHistory::Outcome::Committed);
        QString err;
        const auto commits = ConfigHistory::instance().history(&err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(commits.size(), n + 1);
        QSet<QString> messages;
        for (const auto &c : commits) messages.insert(c.message);
        for (int i = 0; i < n; ++i)
            QVERIFY2(messages.contains(QStringLiteral("concurrent write %1").arg(i)),
                     qPrintable(QStringLiteral("missing concurrent commit %1").arg(i)));
        QVERIFY(!QFileInfo::exists(repo() + QStringLiteral("/.git/index.lock")));
    }

    // ── Secrets, sandbox, paths ─────────────────────────────────────────

    void secretsAreExcludedFromRepoHistoryAndFallback() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        const QString hh = QFileInfo(hermesCfg()).absolutePath();
        QVERIFY(writeAll(hh + QStringLiteral("/.env"), "OPENROUTER_API_KEY=sk-SECRET-CANARY\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/auth.json"), "{\"token\":\"SECRET-CANARY\"}\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/state.db"), "SECRET-CANARY sqlite\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/sessions/s.jsonl"), "SECRET-CANARY session\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/skills/x.md"), "SECRET-CANARY skill\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/caches/c.bin"), "SECRET-CANARY cache\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/logs/errors.log"), "SECRET-CANARY log\n"));
        QVERIFY(writeAll(hh + QStringLiteral("/consiglio-backups/config.yaml.consiglio-bak-20260101-000000"),
                         "SECRET-CANARY old backup\n"));
        QVERIFY(writeAll(QFileInfo(settingsFile()).absolutePath() + QStringLiteral("/metrics.json"),
                         "SECRET-CANARY metrics\n"));
        const auto r = ConfigHistory::instance().ensureInitialized();
        QVERIFY(r.committed());
        QSignalSpy notices(&ConfigHistory::instance(), &ConfigHistory::notice);

        for (const QString &f : repoFiles()) {
            QVERIFY2(!f.contains(QStringLiteral(".env")), qPrintable(f));
            QVERIFY2(!f.contains(QStringLiteral("auth.json")), qPrintable(f));
            QVERIFY2(!f.contains(QStringLiteral("state.db")), qPrintable(f));
            QVERIFY2(!f.contains(QStringLiteral("sessions")), qPrintable(f));
            QVERIFY2(!f.startsWith(QStringLiteral("snapshots/")), qPrintable(f));
            const QByteArray bytes = readAll(QDir(repo()).filePath(f));
            QVERIFY2(!bytes.contains("SECRET-CANARY"), qPrintable(f));
        }
        const auto commits = ConfigHistory::instance().history();
        QVERIFY(!commits.isEmpty());
        for (const auto &c : commits) {
            QVERIFY(!c.files.contains(QStringLiteral("hermes/.env")));
            QVERIFY(!c.files.contains(QStringLiteral("hermes/auth.json")));
        }
        const QString ignore = QString::fromUtf8(readAll(repo() + QStringLiteral("/.gitignore")));
        QVERIFY(ignore.contains(QStringLiteral(".env")));
        QVERIFY(ignore.contains(QStringLiteral("auth.json")));
        QVERIFY(ignore.contains(QStringLiteral("state.db")));
        QVERIFY(ignore.contains(QStringLiteral("sessions/")));
        QVERIFY(ConfigHistory::excludedLabels().join(QStringLiteral(",")).contains(QStringLiteral(".env")));

        // Fallback snapshots also exclude secrets.
        const QString emptyBin = m_root + QStringLiteral("/nogit-bin2");
        QDir().mkpath(emptyBin);
        qputenv("PATH", emptyBin.toUtf8());
        if (!isWindows()) {
            const auto f = ConfigHistory::instance().snapshot(QStringLiteral("fallback secrets check"), false);
            QCOMPARE(f.outcome, ConfigHistory::Outcome::Fallback);
            for (const QString &f2 : QDir(f.snapshotPath).entryList(QDir::Files | QDir::NoDotAndDotDot)) {
                QVERIFY(!f2.contains(QStringLiteral(".env")));
                QVERIFY(!readAll(QDir(f.snapshotPath).filePath(f2)).contains("SECRET-CANARY"));
            }
        }
        qputenv("PATH", m_savedPath);
        Q_UNUSED(notices);
    }

    void sandboxIsolationKeepsHistoryInsideSandbox() {
        if (!gitPresent()) QSKIP("git required");
        const QString realHome = m_root + QStringLiteral("/real-home");
        QDir().mkpath(realHome);
        qputenv("HOME", realHome.toUtf8());
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::repoDir().startsWith(sandboxRoot() + QStringLiteral("/consiglio/")));
        QVERIFY(ConfigHistory::hermesConfigPath().startsWith(sandboxRoot() + QStringLiteral("/.hermes/")));
        const auto r = ConfigHistory::instance().ensureInitialized();
        QVERIFY(r.committed());
        QVERIFY(QFileInfo::exists(repo() + QStringLiteral("/.git")));
        QVERIFY(!QFileInfo::exists(realHome + QStringLiteral("/.config")));
        QVERIFY(!QFileInfo::exists(realHome + QStringLiteral("/.hermes")));
        QVERIFY(QDir(realHome).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
        // A QSettings write through a hooked setter also stays inside sandbox.
        FontSettings fonts;
        fonts.setChatPx(18);
        QVERIFY(QFileInfo::exists(settingsFile()));
        QVERIFY(QDir(realHome).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
        qputenv("HOME", m_savedHome);
    }

    void unicodeAndSpacePathsWork() {
        if (!gitPresent()) QSKIP("git required");
        const QString weird = m_root + QStringLiteral("/space é dir/sub two");
        QVERIFY(AppSandbox::activate(weird));
        removeConfigFiles();
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("caffè"))));
        const QByteArray original = readAll(hermesCfg());
        const auto init = ConfigHistory::instance().ensureInitialized();
        QVERIFY2(init.committed(), qPrintable(init.error));
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("tè"))));
        const auto second = ConfigHistory::instance().snapshot(QStringLiteral("model.default: caffè -> tè"));
        QVERIFY(second.committed());
        const QString diff = ConfigHistory::instance().diff(second.fullCommitId);
        QVERIFY(diff.contains(QStringLiteral("caffè")) || diff.contains(QStringLiteral("t\\303\\250")));
        QString error;
        QVERIFY2(ConfigHistory::instance().restore(init.fullCommitId, &error), qPrintable(error));
        QCOMPARE(readAll(hermesCfg()), original);
    }

    // ── Settings UI page ────────────────────────────────────────────────

    void configVersionsPageListsSnapshotsDetailsAndHasAccessibleControls() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("ui-1"))));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("ui-2"))));
        const auto snap = ConfigHistory::instance().snapshot(QStringLiteral("model.default: ui-1 -> ui-2"));
        QVERIFY(snap.committed());

        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        QCOMPARE(dlg.currentPage(), QStringLiteral("confighistory"));
        QVERIFY(dlg.configHistoryCount() >= 2);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("configHistoryList"));
        QVERIFY(list);
        QVERIFY(!list->accessibleName().isEmpty());
        QVERIFY(!list->toolTip().isEmpty());
        const QString firstText = list->item(0)->text();
        QVERIFY(firstText.contains(snap.commitId));
        QVERIFY(firstText.contains(QStringLiteral("model.default: ui-1 -> ui-2")));
        QVERIFY(firstText.contains(QStringLiteral("hermes/config.yaml")));
        QVERIFY(dlg.configHistoryDiffText().contains(QStringLiteral("ui-2")) ||
                dlg.configHistoryDiffText().contains(QStringLiteral("model.default")));
        for (const char *name : {"configHistoryRestore", "configHistorySnapshot", "configHistoryRefresh",
                                 "configHistoryOpenFolder"}) {
            auto *b = dlg.findChild<QPushButton *>(QLatin1String(name));
            QVERIFY2(b, name);
            QVERIFY2(!b->accessibleName().isEmpty(), name);
            QVERIFY2(!b->toolTip().isEmpty(), name);
        }
        QVERIFY(dlg.configHistoryStatus().contains(QStringLiteral("configuration version")));

        // Snapshot Now button records a manual snapshot after a change.
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("ui-3"))));
        auto *snapBtn = dlg.findChild<QPushButton *>(QStringLiteral("configHistorySnapshot"));
        QVERIFY(snapBtn);
        snapBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(dlg.configHistoryCount() >= 3, 5000);
        QVERIFY(ConfigHistory::instance().history().first().message.contains(QStringLiteral("Manual snapshot")));
        dlg.close();
    }

    void configVersionsPageHandlesEmptyMissingGitAndDamage() {
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        QVERIFY(dlg.configHistoryStatus().contains(QStringLiteral("No configuration versions yet")));
        auto *restore = dlg.findChild<QPushButton *>(QStringLiteral("configHistoryRestore"));
        QVERIFY(!restore->isEnabled());
        dlg.resize(720, 480);
        dlg.show();
        QTest::qWait(60);
        QVERIFY(restore->isVisible());
        QRect buttonRect(restore->mapTo(&dlg, QPoint(0, 0)), restore->size());
        QTest::qWaitFor([&]() {
            buttonRect = QRect(restore->mapTo(&dlg, QPoint(0, 0)), restore->size());
            return dlg.rect().contains(buttonRect);
        }, 5000);
        QVERIFY2(dlg.rect().contains(buttonRect),
                 qPrintable(QStringLiteral("dlg=%1,%2 %3x%4 button=%5,%6 %7x%8")
                                .arg(dlg.x()).arg(dlg.y()).arg(dlg.width()).arg(dlg.height())
                                .arg(buttonRect.x()).arg(buttonRect.y())
                                .arg(buttonRect.width()).arg(buttonRect.height())));

        if (!gitPresent() || isWindows()) { dlg.close(); return; }
        // Git unavailable -> fallback snapshot listed, warning in status.
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        const QString emptyBin = m_root + QStringLiteral("/nogit-ui");
        QDir().mkpath(emptyBin);
        qputenv("PATH", emptyBin.toUtf8());
        const auto fb = ConfigHistory::instance().ensureInitialized();
        QCOMPARE(fb.outcome, ConfigHistory::Outcome::Fallback);
        dlg.refreshConfigHistory();
        QVERIFY(dlg.configHistoryStatus().contains(QStringLiteral("git is not available")));
        QVERIFY(dlg.configHistoryCount() >= 1);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("configHistoryList"));
        QVERIFY(list->item(0)->data(Qt::UserRole).toString().startsWith(QStringLiteral("__fallback__:")));
        list->setCurrentRow(0);
        restore->setEnabled(false);
        QVERIFY(!dlg.restoreSelectedConfigHistory());   // fallback entries are not restorable
        qputenv("PATH", m_savedPath);
        dlg.close();
    }

    void configVersionsPageReadsRepositoryErrorsGracefully() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        // Corrupt the repo while the dialog is open; refresh must show an error
        // and restore must refuse without touching config.
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        QVERIFY(dlg.configHistoryCount() >= 1);
        QDir(repo() + QStringLiteral("/.git")).removeRecursively();
        QDir().mkpath(repo() + QStringLiteral("/.git"));
        writeAll(repo() + QStringLiteral("/.git/HEAD"), "not a repo\n");
        dlg.refreshConfigHistory();
        QVERIFY(dlg.configHistoryStatus().contains(QStringLiteral("couldn't be read")) ||
                dlg.configHistoryStatus().contains(QStringLiteral("damaged")));
        QVERIFY(!dlg.restoreSelectedConfigHistory());
        QCOMPARE(readAll(hermesCfg()), sampleConfig());
        dlg.close();
    }

    void layoutRemainsUsableAtMinimumSizeAndHighScale() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig()));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.resize(720, 480);
        dlg.show();
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        QTest::qWait(100);
        auto *list = dlg.findChild<QListWidget *>(QStringLiteral("configHistoryList"));
        auto *diff = dlg.findChild<QPlainTextEdit *>(QStringLiteral("configHistoryDiff"));
        QVERIFY(list && diff);
        QVERIFY(list->width() > 0 && list->height() > 0);
        QVERIFY(diff->width() > 0 && diff->height() > 0);
        const double oldScale = Theme::instance().scale();
        Theme::instance().setScale(1.5);
        QTest::qWait(100);
        QVERIFY(list->isVisible());
        Theme::instance().setScale(oldScale);
        dlg.close();
    }

    // #191: Restore… is visible and clickable (not wrapped/clipped) on the
    // Config Versions page at compact sizes, and invokes the failsafe confirm.
    void configVersionsRestoreActionVisibleAndClickableAtSmallSizes() {
        if (!gitPresent()) QSKIP("git required");
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("v1"))));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("v2"))));
        QVERIFY(ConfigHistory::instance().snapshot(QStringLiteral("model.default: v1 -> v2")).committed());

        FontSettings fonts;
        for (const QSize &size : {QSize(720, 480), QSize(960, 680)}) {
            SettingsDialog dlg(nullptr, &fonts);
            dlg.resize(size);
            dlg.show();
            dlg.showPage(QStringLiteral("confighistory"));
            dlg.refreshConfigHistory();
            QTest::qWait(80);
            QCoreApplication::processEvents();
            auto *restore = dlg.findChild<QPushButton *>(QStringLiteral("configHistoryRestore"));
            QVERIFY(restore);
            QVERIFY2(restore->isEnabled(), "Restore… should be enabled with history entries");
            QVERIFY2(restore->isVisible(), "Restore… button is hidden");
            QVERIFY(restore->width() > 0 && restore->height() > 0);
            QScrollArea *scroll = nullptr;
            for (QScrollArea *s : dlg.findChildren<QScrollArea *>()) {
                if (s->widget() && s->widget()->isAncestorOf(restore)) { scroll = s; break; }
            }
            QVERIFY2(scroll, "Config Versions page scroll area not found");
            scroll->ensureWidgetVisible(restore);
            QCoreApplication::processEvents();
            const QRect inViewport(restore->mapTo(scroll->viewport(), QPoint(0, 0)), restore->size());
            QVERIFY2(scroll->viewport()->rect().intersects(inViewport),
                     "Restore… button is outside the visible page viewport");
            const QRect inDialog(restore->mapTo(&dlg, QPoint(0, 0)), restore->size());
            QVERIFY2(dlg.rect().contains(inDialog), "Restore… button clipped outside the dialog");
            QRect visibleInViewport = inViewport.intersected(scroll->viewport()->rect());
            QVERIFY2(visibleInViewport.width() >= restore->width() / 2
                         && visibleInViewport.height() >= restore->height() / 2,
                     "Restore… button is mostly clipped");

            // Clicking it runs the restore confirmation path (cancel writes nothing).
            int asked = 0;
            ConfigHistory::setRestoreConfirmHandler([&](QWidget *, const ConfigHistory::Commit &) {
                ++asked;
                return false;
            });
            QTest::mouseClick(restore, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(asked == 1, 3000);
            QVERIFY(dlg.configHistoryStatus().contains(QStringLiteral("Nothing was restored")));
            ConfigHistory::setRestoreConfirmHandler({});
            dlg.close();
            QTest::qWait(30);
        }
    }

    // Visual check harness (run manually with CONSIGLIO_CONFHIST_SHOTS_DIR set):
    // grabs the Config Versions page at light/dark, 720x480 / 1280x800 /
    // 1920x1200 and 100% / 150% zoom. No-op in normal test runs.
    void visualScreenshotsWhenRequested() {
        const QString dir = QString::fromLocal8Bit(qgetenv("CONSIGLIO_CONFHIST_SHOTS_DIR"));
        if (dir.isEmpty()) return;
        if (!gitPresent()) return;
        QDir().mkpath(dir);
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("ui-1"))));
        QVERIFY(ConfigHistory::instance().ensureInitialized().committed());
        QVERIFY(writeAll(hermesCfg(), sampleConfig(QStringLiteral("ui-2"))));
        QVERIFY(ConfigHistory::instance().snapshot(QStringLiteral("model.default: ui-1 -> ui-2")).committed());
        if (qApp) Theme::instance().apply(qApp);
        FontSettings fonts;
        const double oldScale = Theme::instance().scale();
        const Theme::Mode oldMode = Theme::instance().mode();
        for (Theme::Mode mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
            Theme::instance().setMode(mode);
            for (double scale : {1.0, 1.5}) {
                Theme::instance().setScale(scale);
                for (const QSize &size : {QSize(720, 480), QSize(980, 720), QSize(1280, 800), QSize(1920, 1200)}) {
                    SettingsDialog dlg(nullptr, &fonts);
                    dlg.resize(size);
                    dlg.show();
                    dlg.showPage(QStringLiteral("confighistory"));
                    dlg.refreshConfigHistory();
                    QTest::qWait(120);
                    const QString name = QStringLiteral("%1-%2x%3-%4.png")
                        .arg(mode == Theme::Mode::Dark ? QStringLiteral("dark") : QStringLiteral("light"))
                        .arg(size.width()).arg(size.height())
                        .arg(QString::number(int(scale * 100)));
                    QVERIFY2(dlg.grab().save(QDir(dir).filePath(name)), qPrintable(name));
                    dlg.close();
                }
            }
        }
        Theme::instance().setScale(oldScale);
        Theme::instance().setMode(oldMode);
    }
};

QTEST_MAIN(ConfigHistoryTest)
#include "test_confighistory.moc"
