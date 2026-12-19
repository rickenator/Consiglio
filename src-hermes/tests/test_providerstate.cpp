// Shared provider/model coherence: canonical ModelRef parsing/labels/dedupe
// (custom_providers names incl dots/colons, model_aliases, endpoints), one
// Hermes-default apply path with confirm/backup/history + single propagation,
// session-only switches with no bogus ConfigHistory commits, and remote-host
// gating for local config-writing panels.

#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QApplication>
#include <QtTest>

#include "acpclient.h"
#include "appsandbox.h"
#include "confighistory.h"
#include "fontsettings.h"
#include "hermesconfig.h"
#include "hostmanager.h"
#include "localproviderpanel.h"
#include "settingsdialog.h"
#include "providerstate.h"

#ifndef FAKE_ACP_SCRIPT
#error "FAKE_ACP_SCRIPT must point at tests/fake_hermes_acp.py"
#endif

class ProviderStateTest : public QObject {
    Q_OBJECT
    QScopedPointer<QTemporaryDir> m_dir;
    QString m_root;
    QString m_wrapper;
    QByteArray m_savedHome, m_savedBin;

    QString cfgPath() const { return HermesConfig::configPath(); }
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
    void writeWrapper(const QString &extraEnv = QString(), bool configFile = true) {
        m_wrapper = m_root + QStringLiteral("/hermes");
        QFile f(m_wrapper);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QStringLiteral("#!/bin/sh\nexport %3 FAKE_ACP_VERSION=0.23.3 "
                               "FAKE_ACP_FULL_COMMANDS=1 FAKE_ACP_UNIQUE_SESSIONS=1 %1\n"
                               "exec python3 '%2' \"$@\"\n")
                    .arg(extraEnv, QStringLiteral(FAKE_ACP_SCRIPT),
                         configFile ? QStringLiteral("FAKE_ACP_CONFIG_FILE=1") : QString())
                    .toUtf8());
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
    }

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("ConsiglioTest"));
        QCoreApplication::setApplicationName(QStringLiteral("providerstate-test"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        if (QStandardPaths::findExecutable(QStringLiteral("python3")).isEmpty())
            QSKIP("python3 needed for the fake hermes");
#if defined(Q_OS_WIN)
        QSKIP("the fake hermes is a POSIX shell wrapper");
#endif
        m_savedHome = qgetenv("HERMES_HOME");
        m_savedBin = qgetenv("HERMES_BIN");
    }
    void cleanupTestCase() {
        AppSandbox::reset();
        if (m_savedHome.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", m_savedHome);
        if (m_savedBin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", m_savedBin);
        HermesConfig::setConfirmHandler({});
        HermesConfig::setRestoreConfirmHandler({});
        HermesConfig::setExternalEditConfirmHandler({});
    }
    void init() {
        m_dir.reset(new QTemporaryDir());
        m_root = m_dir->filePath(QStringLiteral("sandbox"));
        AppSandbox::activate(m_root);
        QSettings().clear();
        ProviderState::instance().resetForTest();
        writeWrapper();
        HermesConfig::setConfirmHandler({});
        HermesConfig::setRestoreConfirmHandler({});
        HermesConfig::setExternalEditConfirmHandler({});
        ProviderState::instance().refreshHost();
    }

    void canonicalParsingLabelsAliasesAndDedupe() {
        write(cfgPath(),
              "custom_providers:\n"
              "  lefty:\n"
              "    base_url: http://192.168.1.249:8888/v1\n"
              "  \"lefty:8000\":\n"
              "    base_url: http://192.168.1.249:8000/v1\n"
              "  box.lan:\n"
              "    base_url: http://192.168.1.50:8080/v1\n"
              "model_aliases:\n"
              "  fast: custom:lefty:DeepSeek-V4.1-Flash-1214\n"
              "  work: openrouter:anthropic/claude-sonnet-4.5\n");
        ProviderState::instance().reloadConfigCatalog();

        ModelRef r = ProviderState::instance().parseChoice(
            QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"),
            QStringLiteral("DeepSeek-V4.1-Flash-1214"));
        QVERIFY(r.valid);
        QCOMPARE(r.providerId, QStringLiteral("custom"));
        QCOMPARE(r.providerName, QStringLiteral("lefty"));
        QCOMPARE(r.modelId, QStringLiteral("DeepSeek-V4.1-Flash-1214"));
        QCOMPARE(r.baseUrl, QStringLiteral("http://192.168.1.249:8888/v1"));
        QCOMPARE(r.scope, QStringLiteral("session"));
        QVERIFY2(r.label().contains(QStringLiteral("lefty · DeepSeek-V4.1-Flash-1214")), qPrintable(r.label()));
        QVERIFY(r.label().contains(QStringLiteral("@ http://192.168.1.249:8888/v1")));
        QVERIFY(r.tooltip().contains(QStringLiteral("Raw id: custom:lefty:DeepSeek-V4.1-Flash-1214")));
        QVERIFY2(r.tooltip().contains(QStringLiteral("Scope: Model for this session (this tab)")),
                 qPrintable(r.tooltip()));

        // A custom_providers name containing a colon is matched as the longest prefix.
        ModelRef colon = ProviderState::instance().parseChoice(
            QStringLiteral("custom:lefty:8000:Qwen4-35B-A3B-ablate2way"),
            QStringLiteral("Qwen4-35B-A3B-ablate2way"));
        QCOMPARE(colon.providerName, QStringLiteral("lefty:8000"));
        QCOMPARE(colon.modelId, QStringLiteral("Qwen4-35B-A3B-ablate2way"));
        QCOMPARE(colon.baseUrl, QStringLiteral("http://192.168.1.249:8000/v1"));

        // A dotted custom_providers name also works in bare provider:model form.
        ModelRef dotted = ProviderState::instance().parseChoice(QStringLiteral("box.lan:model-a"),
                                                               QStringLiteral("model-a"));
        QCOMPARE(dotted.providerId, QStringLiteral("custom"));
        QCOMPARE(dotted.providerName, QStringLiteral("box.lan"));
        QCOMPARE(dotted.baseUrl, QStringLiteral("http://192.168.1.50:8080/v1"));

        ModelRef generic = ProviderState::instance().parseChoice(
            QStringLiteral("openrouter:anthropic/claude-sonnet-4.5"),
            QStringLiteral("OpenRouter · Claude"), QStringLiteral("OpenRouter"));
        QCOMPARE(generic.providerId, QStringLiteral("openrouter"));
        QCOMPARE(generic.providerName, QStringLiteral("OpenRouter"));
        QCOMPARE(generic.modelId, QStringLiteral("anthropic/claude-sonnet-4.5"));
        QCOMPARE(generic.label(), QStringLiteral("OpenRouter · Claude"));
        QVERIFY(generic.tooltip().contains(QStringLiteral("Raw id: openrouter:anthropic/claude-sonnet-4.5")));

        // model_aliases resolves consistently and shows the resolution.
        ModelRef alias = ProviderState::instance().parseChoice(QStringLiteral("fast"));
        QVERIFY(alias.valid);
        QCOMPARE(alias.alias, QStringLiteral("fast"));
        QCOMPARE(alias.resolvedRaw, QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
        QCOMPARE(alias.providerName, QStringLiteral("lefty"));
        QCOMPARE(alias.modelId, QStringLiteral("DeepSeek-V4.1-Flash-1214"));
        QVERIFY2(alias.label().startsWith(QStringLiteral("fast → ")), qPrintable(alias.label()));
        QVERIFY(alias.tooltip().contains(
            QStringLiteral("Alias: fast → custom:lefty:DeepSeek-V4.1-Flash-1214")));

        // Endpoint/URL parsing and the Hermes-default scope.
        ModelRef endpoint = ProviderState::instance().fromEndpoint(
            QStringLiteral("192.168.1.249:8888"), QStringLiteral("DeepSeek-V4.1-Flash-1214"), 1048576);
        QCOMPARE(endpoint.baseUrl, QStringLiteral("http://192.168.1.249:8888/v1"));
        QCOMPARE(endpoint.providerName, QStringLiteral("lefty"));
        QCOMPARE(endpoint.contextLength, qint64(1048576));
        QCOMPARE(endpoint.scope, QStringLiteral("hermes-default"));
        QVERIFY(endpoint.label().contains(QStringLiteral("lefty · DeepSeek-V4.1-Flash-1214")));
        QVERIFY(endpoint.label().contains(QStringLiteral("@ http://192.168.1.249:8888/v1")));
        QVERIFY(endpoint.tooltip().contains(QStringLiteral("Scope: Hermes default")));

        ModelRef fromCfg = ProviderState::instance().fromConfig(
            QStringLiteral("custom"), QStringLiteral("http://192.168.1.249:8888/v1"), QStringLiteral("qwen-test"));
        QCOMPARE(fromCfg.providerName, QStringLiteral("lefty"));
        QCOMPARE(fromCfg.scope, QStringLiteral("hermes-default"));

        // Alias and its resolved id are the same identity for dedupe.
        QList<ModelRef> refs{ProviderState::instance().parseChoice(QStringLiteral("fast")),
                             ProviderState::instance().parseChoice(
                                 QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"),
                                 QStringLiteral("DeepSeek-V4.1-Flash-1214")),
                             ProviderState::instance().parseChoice(
                                 QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"),
                                 QStringLiteral("DeepSeek-V4.1-Flash-1214"))};
        QCOMPARE(ProviderState::dedupeChoices(refs).size(), 1);
        QCOMPARE(ProviderState::canonicalKey(refs.at(0)), ProviderState::canonicalKey(refs.at(1)));

        QList<ModelRef> fakeDup{ProviderState::instance().parseChoice(QStringLiteral("fake/large"),
                                                                     QStringLiteral("Fake Large")),
                                ProviderState::instance().parseChoice(QStringLiteral("fake/large"),
                                                                     QStringLiteral("Fake Large"))};
        QCOMPARE(ProviderState::dedupeChoices(fakeDup).size(), 1);
    }

    void applyHermesDefaultPropagatesOnceAndRefusesBadContext() {
        write(cfgPath(), "model.provider: custom\n"
                         "model.base_url: http://127.0.0.1:11434/v1\n"
                         "model.default: old-model\n");
        QSignalSpy changed(&ProviderState::instance(), &ProviderState::globalDefaultChanged);
        QSignalSpy applied(&ProviderState::instance(), &ProviderState::globalDefaultApplied);
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return true;
        });

        const ModelRef ref = ProviderState::instance().fromEndpoint(
            QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("qwen-test"), 65536);
        HermesConfig::Result result;
        bool done = false;
        ProviderState::instance().applyHermesDefault(ref, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { result = r; done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 20000);
        QCOMPARE(result.outcome, HermesConfig::Outcome::Applied);
        QCOMPARE(applied.count(), 1);
        QCOMPARE(applied.first().at(0).toString(), QStringLiteral("test-suite"));
        QVERIFY(changed.count() >= 1);
        QVERIFY2(ProviderState::instance().globalDisplayLine().contains(
                     QStringLiteral("Hermes default for new sessions: qwen-test at http://127.0.0.1:11434/v1")),
                 qPrintable(ProviderState::instance().globalDisplayLine()));
        const QByteArray after = bytes(cfgPath());
        QVERIFY(after.contains("model.provider: custom"));
        QVERIFY(after.contains("model.base_url: http://127.0.0.1:11434/v1"));
        QVERIFY(after.contains("model.default: qwen-test"));
        QVERIFY(after.contains("model.context_length: 65536"));
        QVERIFY(!HermesConfig::backups().isEmpty());

        // The legacy dialog applied signal after applyHermesDefault must not
        // double-propagate the identical change.
        QVERIFY(!ProviderState::instance().noteGlobalApplied(ref, QStringLiteral("dialog-applied")));
        QCOMPARE(applied.count(), 1);

        // Context below Hermes's 64K minimum is refused before any confirm/write.
        const int backupsBefore = HermesConfig::backups().size();
        const ModelRef small = ProviderState::instance().fromEndpoint(
            QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("small-model"), 4096);
        bool doneSmall = false;
        HermesConfig::Result smallResult;
        ProviderState::instance().applyHermesDefault(small, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { smallResult = r; doneSmall = true; });
        QTRY_VERIFY_WITH_TIMEOUT(doneSmall, 5000);
        QCOMPARE(smallResult.outcome, HermesConfig::Outcome::Failed);
        QVERIFY(smallResult.error.contains(QStringLiteral("64,000")));
        QVERIFY(smallResult.error.contains(QStringLiteral("Nothing was changed")));
        QCOMPARE(bytes(cfgPath()), after);
        QCOMPARE(HermesConfig::backups().size(), backupsBefore);
        QCOMPARE(applied.count(), 1);

        // Cancel writes nothing and keeps the previous Hermes default.
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return false;
        });
        const ModelRef cancelRef = ProviderState::instance().fromEndpoint(
            QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("cancel-model"), 65536);
        bool doneCancel = false;
        HermesConfig::Result cancelResult;
        ProviderState::instance().applyHermesDefault(cancelRef, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { cancelResult = r; doneCancel = true; });
        QTRY_VERIFY_WITH_TIMEOUT(doneCancel, 10000);
        QCOMPARE(cancelResult.outcome, HermesConfig::Outcome::Cancelled);
        QCOMPARE(bytes(cfgPath()), after);
        QCOMPARE(applied.count(), 1);
        QVERIFY(ProviderState::instance().globalDisplayLine().contains(QStringLiteral("qwen-test")));
        HermesConfig::setConfirmHandler({});
    }

    void remoteHostRefusesLocalWritesAndPanelExplainsWhy() {
        HostProfile remote;
        remote.id = QStringLiteral("remote1");
        remote.label = QStringLiteral("box");
        remote.destination = QStringLiteral("rick@box");
        HostManager::writeSettings({HostManager::localProfile(), remote}, QStringLiteral("remote1"));
        QSignalSpy hostChanged(&ProviderState::instance(), &ProviderState::hostChanged);
        ProviderState::instance().refreshHost();
        QVERIFY(ProviderState::instance().isRemoteHost());
        QCOMPARE(ProviderState::instance().activeHostName(), QStringLiteral("box"));
        QVERIFY(ProviderState::instance().globalDisplayLine().contains(QStringLiteral("remote host")));
        QVERIFY(hostChanged.count() >= 1);

        write(cfgPath(), "model.provider: custom\nmodel.default: keep-local\n");
        const QByteArray before = bytes(cfgPath());
        bool done = false;
        HermesConfig::Result result;
        const ModelRef ref = ProviderState::instance().fromEndpoint(
            QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("qwen-test"));
        ProviderState::instance().applyHermesDefault(ref, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { result = r; done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
        QCOMPARE(result.outcome, HermesConfig::Outcome::Failed);
        QVERIFY(result.error.contains(QStringLiteral("box")));
        QVERIFY(result.error.contains(QStringLiteral("won't write")));
        QCOMPARE(bytes(cfgPath()), before);

        // The local config-writing panel clearly says the provider lives on
        // the remote host and does not write local config.
        LocalProviderPanel panel;
        QVERIFY(!panel.available());
        auto *unavail = panel.findChild<QLabel *>(QStringLiteral("providerUnavailable"));
        QVERIFY(unavail && !unavail->isHidden());
        QVERIFY2(unavail->text().contains(QStringLiteral("box")), qPrintable(unavail->text()));
        QVERIFY(unavail->text().contains(QStringLiteral("will not write this machine's config")));
        QVERIFY(!panel.findChild<QPushButton *>(QStringLiteral("providerApply"))->isEnabled());

        // Switching back to This Machine restores the local provider panel.
        HostManager::writeSettings({HostManager::localProfile(), remote}, QLatin1String(HostManager::localId()));
        ProviderState::instance().refreshHost();
        QVERIFY(!ProviderState::instance().isRemoteHost());
        panel.refreshHostState();
        QVERIFY(panel.available());
    }

    void configurationSetModelDefaultPropagatesAndReloadNotifiesRestore() {
        write(cfgPath(), "model.provider: custom\n"
                         "model.base_url: http://127.0.0.1:11434/v1\n"
                         "model.default: old-model\n");
        ConfigHistory::instance().ensureInitialized();
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return true;
        });
        QSignalSpy applied(&ProviderState::instance(), &ProviderState::globalDefaultApplied);

        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("config"));
        auto *key = dlg.findChild<QLineEdit *>(QStringLiteral("configSetKey"));
        auto *val = dlg.findChild<QLineEdit *>(QStringLiteral("configSetValue"));
        auto *set = dlg.findChild<QPushButton *>(QStringLiteral("configSetApply"));
        QVERIFY(key && val && set);
        key->setText(QStringLiteral("model.default"));
        val->setText(QStringLiteral("qwen-set"));
        set->click();
        QTRY_VERIFY_WITH_TIMEOUT(applied.count() >= 1, 15000);
        QCOMPARE(applied.last().at(0).toString(), QStringLiteral("configuration-set"));
        QTRY_VERIFY_WITH_TIMEOUT(ProviderState::instance().globalDisplayLine().contains(
                                     QStringLiteral("qwen-set")), 10000);
        QCOMPARE(applied.count(), 1);
        QVERIFY(bytes(cfgPath()).contains("model.default: qwen-set"));
        QVERIFY(ConfigHistory::instance().history().first().message.contains(QStringLiteral("model.default")));
        dlg.close();
        HermesConfig::setConfirmHandler({});

        // Config restore / Local Model share the same notify path.
        write(cfgPath(), "model.provider: custom\n"
                         "model.base_url: http://127.0.0.1:11434/v1\n"
                         "model.default: restored-model\n");
        const int beforeReload = applied.count();
        ProviderState::instance().reloadAndNotifyApplied(QStringLiteral("config-restore"), this);
        QTRY_VERIFY_WITH_TIMEOUT(applied.count() == beforeReload + 1, 10000);
        QCOMPARE(applied.last().at(0).toString(), QStringLiteral("config-restore"));
        QTRY_VERIFY_WITH_TIMEOUT(ProviderState::instance().globalDisplayLine().contains(
                                     QStringLiteral("restored-model")), 10000);
    }

    void mismatchWarningIsNonBlockingAndConfirmUsesExplicitScopeWording() {
        write(cfgPath(),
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
              "      - Qwen4-35B-A3B-ablate2way\n");
        bool globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        QVERIFY2(ProviderState::instance().globalDisplayLine().contains(
                     QStringLiteral("Hermes default for new sessions: GLM-5.3-Flash at "
                                    "http://192.168.1.243:8084/v1")),
                 qPrintable(ProviderState::instance().globalDisplayLine()));
        const QString warning = ProviderState::instance().globalMismatchWarning();
        QVERIFY2(warning.contains(QStringLiteral("mismatch")), qPrintable(warning));
        QVERIFY2(warning.contains(QStringLiteral("GLM-5.3-Flash")), qPrintable(warning));
        QVERIFY2(warning.contains(QStringLiteral("warning only")), qPrintable(warning));

        // Consistent config has no warning.
        write(cfgPath(),
              "model.provider: custom\n"
              "model.base_url: http://192.168.1.249:8000/v1\n"
              "model.default: GLM-5.3-Flash\n"
              "custom_providers:\n"
              "  \"lefty:8000\":\n"
              "    base_url: http://192.168.1.249:8000/v1\n"
              "    models:\n"
              "      - GLM-5.3-Flash\n"
              "  godzilla-abliterated:\n"
              "    base_url: http://192.168.1.243:8084/v1\n"
              "    models:\n"
              "      - Qwen4-35B-A3B-ablate2way\n");
        globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        QVERIFY2(ProviderState::instance().globalMismatchWarning().isEmpty(),
                 qPrintable(ProviderState::instance().globalMismatchWarning()));

        // Alias pointing at a different endpoint also warns (non-blocking).
        write(cfgPath(),
              "model.provider: custom\n"
              "model.base_url: http://192.168.1.243:8084/v1\n"
              "model.default: fast\n"
              "custom_providers:\n"
              "  lefty:\n"
              "    base_url: http://192.168.1.249:8888/v1\n"
              "  godzilla-abliterated:\n"
              "    base_url: http://192.168.1.243:8084/v1\n"
              "model_aliases:\n"
              "  fast: custom:lefty:DeepSeek-V4.1-Flash-1214\n");
        globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        QVERIFY2(ProviderState::instance().globalMismatchWarning().contains(QStringLiteral("alias")),
                 qPrintable(ProviderState::instance().globalMismatchWarning()));

        // The default confirmation dialog uses the explicit global scope
        // wording and still lets the change proceed (mismatch is a warning,
        // not a hard block).
        write(cfgPath(), "model.provider: custom\n"
                         "model.base_url: http://127.0.0.1:11434/v1\n"
                         "model.default: old-model\n");
        QSignalSpy applied(&ProviderState::instance(), &ProviderState::globalDefaultApplied);
        QString dialogTitle, appliesTo;
        bool sawDialog = false;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, [&]() {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                auto *d = qobject_cast<QDialog *>(t);
                if (!d || !d->isVisible() || d->objectName() != QLatin1String("confirmConfigChanges")) continue;
                dialogTitle = d->windowTitle();
                if (auto *a = d->findChild<QLabel *>(QStringLiteral("configChangesAppliesTo")))
                    appliesTo = a->text();
                sawDialog = true;
                timer.stop();
                d->reject();
                return;
            }
        });
        timer.start();
        const ModelRef ref = ProviderState::instance().fromEndpoint(
            QStringLiteral("http://127.0.0.1:11434/v1"), QStringLiteral("qwen-test"), 65536);
        bool done = false;
        HermesConfig::Result result;
        ProviderState::instance().applyHermesDefault(ref, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { result = r; done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
        timer.stop();
        QVERIFY2(sawDialog, "default confirm dialog was not shown");
        QCOMPARE(dialogTitle, QStringLiteral("Change Hermes default model?"));
        QVERIFY2(appliesTo.contains(QStringLiteral("Applies to: Hermes default for new sessions.")),
                 qPrintable(appliesTo));
        QVERIFY2(appliesTo.contains(QStringLiteral("Current session:")), qPrintable(appliesTo));
        QVERIFY2(appliesTo.contains(QStringLiteral("next session")) ||
                 appliesTo.contains(QStringLiteral("will switch to")), qPrintable(appliesTo));
        QCOMPARE(result.outcome, HermesConfig::Outcome::Cancelled);
        QCOMPARE(bytes(cfgPath()), QByteArray("model.provider: custom\n"
                                              "model.base_url: http://127.0.0.1:11434/v1\n"
                                              "model.default: old-model\n"));
        QCOMPARE(applied.count(), 0);

        // Confirming proceeds despite any mismatch warning.
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return true;
        });
        done = false;
        ProviderState::instance().applyHermesDefault(ref, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { result = r; done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
        QCOMPARE(result.outcome, HermesConfig::Outcome::Applied);
        QCOMPARE(applied.count(), 1);
        HermesConfig::setConfirmHandler({});
    }

    void sessionSwitchIsSessionOnlyAndCreatesNoHistoryCommit() {
        writeWrapper(QStringLiteral("FAKE_ACP_CUSTOM_CHOICES=1"), false);
        write(cfgPath(), "model.provider: custom\n"
                         "model.base_url: http://127.0.0.1:9/v1\n"
                         "model.default: fake/model\n");
        ConfigHistory::instance().ensureInitialized();
        const int historyBefore = ConfigHistory::instance().history().size();
        const QByteArray configBefore = bytes(cfgPath());

        AcpClient client;
        QSignalSpy connected(&client, &AcpClient::connected);
        QSignalSpy ready(&client, &AcpClient::ready);
        QSignalSpy succeeded(&client, &AcpClient::configChangeSucceeded);
        QVERIFY(client.launch(m_wrapper));
        QTRY_VERIFY_WITH_TIMEOUT(connected.count() >= 1, 15000);
        QVERIFY(client.newSession(m_dir->path()));
        QTRY_VERIFY_WITH_TIMEOUT(ready.count() >= 1, 15000);

        ProviderState::instance().syncSession(&client, QStringLiteral("test"));
        QVERIFY(ProviderState::instance().sessionModel(&client).valid);
        QCOMPARE(ProviderState::instance().sessionModel(&client).scope, QStringLiteral("session"));

        ModelRef lefty;
        for (const ModelRef &r : ProviderState::instance().choicesForClient(&client))
            if (r.providerName == QLatin1String("lefty")) { lefty = r; break; }
        QVERIFY2(lefty.valid, "custom:lefty choice missing");
        QString error;
        QVERIFY2(ProviderState::instance().switchSessionModel(&client, lefty, &error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(succeeded.count() >= 1, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(ProviderState::instance().sessionModel(&client).providerName,
                                  QStringLiteral("lefty"), 10000);
        // Session-only switch: config.yaml untouched, no bogus ConfigHistory commit.
        QCOMPARE(bytes(cfgPath()), configBefore);
        QCOMPARE(ConfigHistory::instance().history().size(), historyBefore);

        ModelRef invalid;
        QVERIFY(!ProviderState::instance().switchSessionModel(&client, invalid, &error));
        QVERIFY(error.contains(QStringLiteral("valid")));
        client.shutdown();
        writeWrapper();
    }
    // #194: list-form custom_providers entries with nested models mappings
    // must all be parsed (not truncated at the first models: block), so every
    // provider has its endpoint, model catalogue and mismatch metadata.
    void listFormCustomProvidersNestedModelsParseAll() {
        write(cfgPath(),
              "custom_providers:\n"
              "  - name: 192.168.1.249:8888\n"
              "    base_url: http://192.168.1.249:8888/v1\n"
              "    model: DeepSeek-V4.1-Flash-1214\n"
              "    key_env: HERMES_CUSTOM_LEFTY_KEY\n"
              "    models:\n"
              "      DeepSeek-V4.1-Flash-1214:\n"
              "        context_length: 600000\n"
              "    reasoning_efforts:\n"
              "      - none\n"
              "      - low\n"
              "    extra_body:\n"
              "      chat_template_kwargs:\n"
              "        enable_thinking: false\n"
              "  - name: godzilla-abliterated\n"
              "    base_url: http://192.168.1.243:8084/v1\n"
              "    model: Qwen4-35B-A3B-ablate2way\n"
              "    models:\n"
              "      Qwen4-35B-A3B-ablate2way:\n"
              "        context_length: 262144\n"
              "  - name: 192.168.1.249:8000\n"
              "    base_url: http://192.168.1.249:8000/v1\n"
              "    model: GLM-5.3-Flash\n"
              "    models:\n"
              "      GLM-5.3-Flash:\n"
              "        context_length: 1048576\n"
              "model.provider: custom\n"
              "model.base_url: http://192.168.1.243:8084/v1\n"
              "model.default: GLM-5.3-Flash\n");
        ProviderState::instance().reloadConfigCatalog();
        const QMap<QString, QString> cp = ProviderState::instance().customProviders();
        QCOMPARE(cp.size(), 3);
        QCOMPARE(cp.value(QStringLiteral("192.168.1.249:8888")), QStringLiteral("http://192.168.1.249:8888/v1"));
        QCOMPARE(cp.value(QStringLiteral("godzilla-abliterated")), QStringLiteral("http://192.168.1.243:8084/v1"));
        QCOMPARE(cp.value(QStringLiteral("192.168.1.249:8000")), QStringLiteral("http://192.168.1.249:8000/v1"));

        // Non-first providers resolve endpoint labels + Endpoint tooltip.
        ModelRef god = ProviderState::instance().parseChoice(
            QStringLiteral("custom:godzilla-abliterated:Qwen4-35B-A3B-ablate2way"),
            QStringLiteral("Qwen4-35B-A3B-ablate2way"));
        QCOMPARE(god.providerName, QStringLiteral("godzilla-abliterated"));
        QCOMPARE(god.baseUrl, QStringLiteral("http://192.168.1.243:8084/v1"));
        QVERIFY2(god.label().contains(QStringLiteral("@ http://192.168.1.243:8084/v1")), qPrintable(god.label()));
        QVERIFY2(god.tooltip().contains(QStringLiteral("Endpoint: http://192.168.1.243:8084/v1")),
                 qPrintable(god.tooltip()));
        ModelRef glm = ProviderState::instance().parseChoice(
            QStringLiteral("custom:192.168.1.249:8000:GLM-5.3-Flash"),
            QStringLiteral("GLM-5.3-Flash"));
        QCOMPARE(glm.baseUrl, QStringLiteral("http://192.168.1.249:8000/v1"));

        // Mismatch warning fires for list-form metadata: GLM belongs to lefty:8000
        // while Hermes is configured for godzilla:8084.
        bool globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        const QString warning = ProviderState::instance().globalMismatchWarning();
        QVERIFY2(warning.contains(QStringLiteral("mismatch")), qPrintable(warning));
        QVERIFY2(warning.contains(QStringLiteral("GLM-5.3-Flash")), qPrintable(warning));

        // A global apply of a non-first provider writes band base_url + default
        // together (never model.default with a stale endpoint).
        HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) {
            return true;
        });
        bool done = false;
        HermesConfig::Result result;
        ProviderState::instance().applyHermesDefault(god, QStringLiteral("test-suite"), nullptr,
            [&](const HermesConfig::Result &r) { result = r; done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, 20000);
        QCOMPARE(result.outcome, HermesConfig::Outcome::Applied);
        const QByteArray after = bytes(cfgPath());
        QVERIFY2(after.contains("model.base_url: http://192.168.1.243:8084/v1"), after.constData());
        QVERIFY2(after.contains("model.default: Qwen4-35B-A3B-ablate2way"), after.constData());
        HermesConfig::setConfirmHandler({});
    }

    // #196: a coherent config must not warn just because another provider
    // entry lists the same model id at a different endpoint (e.g.
    // godzilla-stock 8083 vs godzilla-abliterated 8084 sharing
    // Qwen4-35B-A3B-ablate2way, or 192.168.1.249:8888 vs lefty-nothink sharing
    // DeepSeek-V4.1-Flash-1214). Warn only when the active provider does not
    // list the default itself.
    void sharedModelAcrossProvidersNoFalseMismatch() {
        write(cfgPath(),
              "custom_providers:\n"
              "  - name: godzilla-stock\n"
              "    base_url: http://192.168.1.243:8083/v1\n"
              "    model: Qwen4-35B-A3B-stock\n"
              "    models:\n"
              "      Qwen4-35B-A3B-stock:\n"
              "        context_length: 8192\n"
              "      Qwen4-35B-A3B-ablate2way:\n"
              "        context_length: 8192\n"
              "  - name: godzilla-abliterated\n"
              "    base_url: http://192.168.1.243:8084/v1\n"
              "    model: Qwen4-35B-A3B-ablate2way\n"
              "    models:\n"
              "      Qwen4-35B-A3B-ablate2way:\n"
              "        context_length: 262144\n"
              "  - name: 192.168.1.249:8888\n"
              "    base_url: http://192.168.1.249:8888/v1\n"
              "    model: DeepSeek-V4.1-Flash-1214\n"
              "    models:\n"
              "      DeepSeek-V4.1-Flash-1214:\n"
              "        context_length: 600000\n"
              "  - name: lefty-nothink\n"
              "    base_url: http://lefty:8888/v1\n"
              "    model: DeepSeek-V4.1-Flash-1214\n"
              "    models:\n"
              "      DeepSeek-V4.1-Flash-1214:\n"
              "        context_length: 600000\n"
              "model.provider: custom\n"
              "model.base_url: http://192.168.1.243:8084/v1\n"
              "model.default: Qwen4-35B-A3B-ablate2way\n");
        bool globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        QVERIFY2(ProviderState::instance().globalMismatchWarning().isEmpty(),
                 qPrintable(ProviderState::instance().globalMismatchWarning()));

        // Second coherent shared-model pair: lefty-nothink lists DeepSeek.
        write(cfgPath(),
              "custom_providers:\n"
              "  - name: 192.168.1.249:8888\n"
              "    base_url: http://192.168.1.249:8888/v1\n"
              "    model: DeepSeek-V4.1-Flash-1214\n"
              "    models:\n"
              "      DeepSeek-V4.1-Flash-1214:\n"
              "        context_length: 600000\n"
              "  - name: lefty-nothink\n"
              "    base_url: http://lefty:8888/v1\n"
              "    model: DeepSeek-V4.1-Flash-1214\n"
              "    models:\n"
              "      DeepSeek-V4.1-Flash-1214:\n"
              "        context_length: 600000\n"
              "model.provider: custom\n"
              "model.base_url: http://lefty:8888/v1\n"
              "model.default: DeepSeek-V4.1-Flash-1214\n");
        globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        QVERIFY2(ProviderState::instance().globalMismatchWarning().isEmpty(),
                 qPrintable(ProviderState::instance().globalMismatchWarning()));

        // Genuine mismatch: active provider does not list the default, another
        // provider does -> warning still fires.
        write(cfgPath(),
              "custom_providers:\n"
              "  - name: godzilla-stock\n"
              "    base_url: http://192.168.1.243:8083/v1\n"
              "    model: Qwen4-35B-A3B-stock\n"
              "    models:\n"
              "      Qwen4-35B-A3B-ablate2way:\n"
              "        context_length: 8192\n"
              "  - name: godzilla-abliterated\n"
              "    base_url: http://192.168.1.243:8084/v1\n"
              "    model: Qwen4-35B-A3B-stock\n"
              "    models:\n"
              "      Qwen4-35B-A3B-stock:\n"
              "        context_length: 8192\n"
              "model.provider: custom\n"
              "model.base_url: http://192.168.1.243:8084/v1\n"
              "model.default: Qwen4-35B-A3B-ablate2way\n");
        globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        const QString warning = ProviderState::instance().globalMismatchWarning();
        QVERIFY2(warning.contains(QStringLiteral("mismatch")), qPrintable(warning));
        QVERIFY2(warning.contains(QStringLiteral("godzilla-stock")), qPrintable(warning));
    }

    // #195: Configuration Set for model.* uses the same Hermes-default
    // confirm title/scope/current-session wording as every other global path.
    void configurationSetModelDefaultConfirmShowsScopeWording() {
        write(cfgPath(), "model.provider: custom\n"
                         "model.base_url: http://127.0.0.1:11434/v1\n"
                         "model.default: old-model\n");
        bool globalDone = false;
        ProviderState::instance().refreshGlobal(this, [&]() { globalDone = true; });
        QTRY_VERIFY_WITH_TIMEOUT(globalDone, 10000);
        HermesConfig::setConfirmHandler({});

        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.showPage(QStringLiteral("config"));
        auto *key = dlg.findChild<QLineEdit *>(QStringLiteral("configSetKey"));
        auto *val = dlg.findChild<QLineEdit *>(QStringLiteral("configSetValue"));
        auto *set = dlg.findChild<QPushButton *>(QStringLiteral("configSetApply"));
        QVERIFY(key && val && set);
        key->setText(QStringLiteral("model.default"));
        val->setText(QStringLiteral("new-model"));

        QString dialogTitle, appliesTo;
        bool sawDialog = false;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, [&]() {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                auto *d = qobject_cast<QDialog *>(t);
                if (!d || !d->isVisible() || d->objectName() != QLatin1String("confirmConfigChanges")) continue;
                dialogTitle = d->windowTitle();
                if (auto *a = d->findChild<QLabel *>(QStringLiteral("configChangesAppliesTo")))
                    appliesTo = a->text();
                sawDialog = true;
                timer.stop();
                d->reject();
                return;
            }
        });
        timer.start();
        set->click();
        QTRY_VERIFY_WITH_TIMEOUT(sawDialog, 15000);
        timer.stop();
        QCOMPARE(dialogTitle, QStringLiteral("Change Hermes default model?"));
        QVERIFY2(appliesTo.contains(QStringLiteral("Applies to: Hermes default for new sessions.")),
                 qPrintable(appliesTo));
        QVERIFY2(appliesTo.contains(QStringLiteral("Current session:")), qPrintable(appliesTo));
        QVERIFY2(bytes(cfgPath()).contains("model.default: old-model"), "cancel must not write");
        dlg.close();
    }
};

QTEST_MAIN(ProviderStateTest)
#include "test_providerstate.moc"
