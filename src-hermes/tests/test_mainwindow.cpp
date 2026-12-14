// Integration tests for the Hermes GUI: the main window driven against the
// scripted ACP agent (fake_hermes_acp.py), offscreen.
#include "mainwindow.h"
#include "commanddialog.h"
#include "commandui.h"

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QMenuBar>
#include <QPushButton>
#include <QTemporaryDir>
#include <QToolBar>
#include <QToolButton>
#include <QtTest>

#ifndef FAKE_ACP_SCRIPT
#error "FAKE_ACP_SCRIPT must point at tests/fake_hermes_acp.py"
#endif

class MainWindowTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    QString m_wrapper;
    QString m_log;

    void writeWrapper(const QString &extraEnv = QString()) {
        m_wrapper = m_dir.filePath(QStringLiteral("hermes"));
        QFile f(m_wrapper);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QStringLiteral("#!/bin/sh\nexport FAKE_ACP_VERSION=0.23.3 FAKE_ACP_FULL_COMMANDS=1 FAKE_ACP_LOG='%1' %2\n"
                               "exec python3 '%3' \"$@\"\n")
                    .arg(m_log, extraEnv, QStringLiteral(FAKE_ACP_SCRIPT)).toUtf8());
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    MainWindow *makeWindow() {
        MainWindow::Options o;
        o.executable = m_wrapper;
        o.centerOnScreen = false;
        auto *w = new MainWindow(o);
        w->resize(1280, 820);
        w->show();
        return w;
    }
    static bool waitDiscovered(MainWindow *w) {
        // Discovery needs a live session (Hermes answers /commands per session).
        if (!QTest::qWaitFor([w]() { return w->stateText().startsWith("Connected") || w->client()->isReady(); }, 15000))
            return false;
        if (!w->client()->isReady()) w->startNewSession();
        return QTest::qWaitFor([w]() { return w->catalog()->listingComplete() && !w->stateText().startsWith("Running"); }, 15000);
    }
    QList<QJsonObject> logged(const QString &method) const {
        QList<QJsonObject> out;
        QFile f(m_log);
        if (!f.open(QIODevice::ReadOnly)) return out;
        for (const QByteArray &line : f.readAll().split('\n')) {
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (o.value("method").toString() == method) out.append(o);
        }
        return out;
    }
    static QString liveBody(QDialog *d) {
        QString out;
        for (auto *t : d->findChildren<QPlainTextEdit *>()) out += t->toPlainText() + QLatin1Char('\n');
        return out;
    }
    static QList<QAction *> allActions(QMenu *menu) {
        QList<QAction *> out;
        for (QAction *a : menu->actions()) {
            out.append(a);
            if (a->menu()) out += allActions(a->menu());
        }
        return out;
    }
    static QAction *findCommand(QMenu *menu, const QString &name) {
        for (QAction *a : allActions(menu))
            if (a->property("catalogCommand").toString() == name) return a;
        return nullptr;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        qputenv("XDG_CONFIG_HOME", m_dir.filePath("config").toUtf8());
        qputenv("HERMES_HOME", m_dir.filePath("hermes-home").toUtf8());
        QCoreApplication::setOrganizationName("AnivizaTest");
        QCoreApplication::setApplicationName("ConsiglioMainWindowTest");
        m_log = m_dir.filePath("acp.log");
    }
    void init() {
        QFile::remove(m_log);
        writeWrapper();
        CommandCatalog::clearCache();
    }

    // Commands come from Hermes (ACP + /commands pages), quietly.
    void discoversEveryCommandQuietly() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY2(w->catalog()->count() >= 30, qPrintable(QString::number(w->catalog()->count())));
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady() || !w->chat()->hasConversation(), 5000);
        QCOMPARE(w->chat()->blockCount(), 0);           // discovery never shows in the chat
        // Every command is in the palette and in some menu.
        const QList<PaletteAction> pal = w->palette()->actions();
        QSet<QString> ids;
        for (const auto &p : pal) ids.insert(p.id);
        QList<QAction *> menuActions;
        for (QAction *top : w->menuBar()->actions()) if (top->menu()) menuActions += allActions(top->menu());
        QSet<QString> inMenus;
        for (QAction *a : menuActions) inMenus.insert(a->property("catalogCommand").toString());
        for (const auto &c : w->catalog()->commands()) {
            QVERIFY2(ids.contains('/' + c.name), qPrintable("palette lacks /" + c.name));
            QVERIFY2(inMenus.contains(c.name), qPrintable("menus lack /" + c.name));
        }
    }

    // A command a Hermes update adds appears without a Consiglio release.
    void newCommandsFromUpdateAppear() {
        writeWrapper(QStringLiteral("FAKE_ACP_NEW_COMMAND=zz-newfeature"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->catalog()->contains("zz-newfeature"));
        QAction *a = findCommand(w->hermesMenu(), "zz-newfeature");
        QVERIFY(a);
        QVERIFY(!a->menu());                             // unknown commands open the console, no choice submenu
        bool inPalette = false;
        QString badge;
        for (const auto &p : w->palette()->actions()) {
            if (p.id == "/zz-newfeature") { inPalette = true; badge = p.badge; }
        }
        QVERIFY(inPalette);
        QCOMPARE(badge, QString("Chat"));
        QScopedPointer<QDialog> d(w->createCommandDialog("zz-newfeature"));
        QVERIFY(qobject_cast<CommandDialog *>(d.data()));
    }

    void everyControlIsLabelled() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        for (const QString &id : w->actionIds()) {
            QAction *a = w->action(id);
            QVERIFY2(!a->toolTip().isEmpty(), qPrintable(id));
            QVERIFY2(!a->text().isEmpty(), qPrintable(id));
        }
        for (const char *id : {"app:new-session", "app:palette", "app:settings", "app:stop", "app:quit", "app:sidebar"}) {
            QVERIFY2(w->action(id), id);
            QVERIFY2(!w->action(id)->shortcut().isEmpty(), id);
        }
        QVERIFY(w->shortcutList().size() >= 10);
        for (QWidget *c : w->toolbar()->findChildren<QWidget *>()) {
            if (!qobject_cast<QToolButton *>(c) && !qobject_cast<QComboBox *>(c)) continue;
            if (c->objectName().startsWith("qt_")) continue;  // Qt's own overflow button
            if (qobject_cast<QComboBox *>(c->parentWidget())) continue;
            QVERIFY2(!c->toolTip().isEmpty(), qPrintable(c->metaObject()->className() + (" " + c->objectName())));
            QVERIFY2(!c->accessibleName().isEmpty() || (qobject_cast<QToolButton *>(c) && qobject_cast<QToolButton *>(c)->defaultAction()),
                     qPrintable(c->objectName()));
        }
    }

    // Goal lives with the other automation commands — no dedicated Goal menu —
    // and opens the live panel rather than echoing a /command into chat.
    void goalOpensLivePanel() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        for (QAction *top : w->menuBar()->actions())
            QVERIFY2(top->text().remove('&') != "Goal", "no dedicated Goal menu");
        for (QWidget *c : w->toolbar()->findChildren<QWidget *>())
            QVERIFY2(!c->objectName().contains("goal", Qt::CaseInsensitive), qPrintable(c->objectName()));
        QAction *goal = findCommand(w->hermesMenu(), "goal");
        QVERIFY(goal);
        QVERIFY(!goal->menu());
        QAction *group = nullptr;
        for (QAction *a : w->hermesMenu()->actions())
            if (a->menu() && a->menu()->actions().contains(goal)) group = a;
        QVERIFY(group);
        QCOMPARE(group->property("catalogGroup").toString(), QString("automation"));
        // A typed /goal line in the chat still works.
        QVERIFY(w->runCommand("/goal ship the release notes"));
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith("Ready"), 10000);
        QScopedPointer<QDialog> d(w->createCommandDialog("goal"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        QCOMPARE(host->plan().archetype, CommandArchetype::LivePanel);
        host->setLiveAction(QStringLiteral("set"));
        host->setTextArgument(QStringLiteral("write the changelog"));
        // Bug 002: the syntax comes from the live catalog ("-- <text>"), and
        // setting a goal is a visible turn.
        QCOMPARE(host->commandLine(), QString("/goal -- write the changelog"));
        QCOMPARE(host->applyRequest().method, CommandApply::SendPrompt);
        QCOMPARE(host->applyRequest().keepOpen, false);
        bool inPalette = false;
        QString badge;
        for (const auto &p : w->palette()->actions()) {
            if (p.id == "/goal") { inPalette = true; badge = p.badge; }
        }
        QVERIFY(inPalette);
        QCOMPARE(badge, QString("Dialog"));
        QCOMPARE(CommandUi::badgeFor(QStringLiteral("subgoal")), QString("Dialog"));
    }


    void modelsDialogAppliesOnlyOnSave() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->configOptions().isEmpty(), 10000);
        QScopedPointer<QDialog> d(w->createCommandDialog("models"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        QVERIFY(host->pickerCount() >= 2);
        QCOMPARE(host->selectedValue(), QString("fake/model"));
        QVERIFY(host->previewBody().contains("fake"));
        QVERIFY(!host->saveButton()->isEnabled());          // nothing dirty yet
        QCOMPARE(logged("session/set_config_option").size(), 0);
        host->setSelectedValue("fake/large");
        QVERIFY(host->isDirty());
        QVERIFY(host->previewHeadline().contains("Large") || host->previewBody().contains("fake/large"));
        QVERIFY(host->saveButton()->isEnabled());
        QCOMPARE(logged("session/set_config_option").size(), 0);
        const auto req = host->applyRequest();
        QCOMPARE(req.method, CommandApply::ConfigOption);
        QCOMPARE(req.configId, QString("model"));
        QCOMPARE(req.value, QString("fake/large"));
        QString badge;
        for (const auto &p : w->palette()->actions()) if (p.id == "/model") badge = p.badge;
        QCOMPARE(badge, QString("Dialog"));
    }

    void helloWorldTurn() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->blockCount() >= 2, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(w->stateText().startsWith("Ready"), true, 10000);
        QCOMPARE(logged("session/prompt").size() >= 1, true);
    }

    void configComboSetsOption() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand("hello"));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo("reasoning_effort"), 10000);
        QComboBox *c = w->configCombo("reasoning_effort");
        QVERIFY(!c->toolTip().isEmpty());
        QVERIFY(!c->accessibleName().isEmpty());
        const int high = c->findData("high");
        QVERIFY(high >= 0);
        c->setCurrentIndex(high);
        emit c->activated(high);                         // what a user pick emits
        QTRY_VERIFY_WITH_TIMEOUT(!logged("session/set_config_option").isEmpty(), 5000);
        const QJsonObject p = logged("session/set_config_option").last().value("params").toObject();
        QCOMPARE(p.value("configId").toString(), QString("reasoning_effort"));
        QCOMPARE(p.value("value").toString(), QString("high"));
    }

    void stopCancelsTurn() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand("slow"));
        QTRY_VERIFY_WITH_TIMEOUT(w->action("app:stop")->isEnabled(), 10000);
        // Wait until the prompt has actually reached the agent (it may be
        // queued behind a quiet discovery command first).
        QTRY_VERIFY_WITH_TIMEOUT(QString::fromUtf8(QJsonDocument(logged("session/prompt").isEmpty() ? QJsonObject()
                                     : logged("session/prompt").last()).toJson()).contains("\"slow\""), 10000);
        w->action("app:stop")->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!logged("session/cancel").isEmpty(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->action("app:stop")->isEnabled(), 5000);
    }

    void commandDialogForArgs() {
        // Bug 001: the Queue dialog never asks Hermes anything and Save fills
        // Consiglio's own queue; the first prompt goes out right away when idle,
        // the next one after that turn finishes, each as a visible turn.
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        const int promptsBefore = logged("session/prompt").size();
        QScopedPointer<QDialog> d(w->createCommandDialog("queue"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        w->wireCommandDialog(host);
        QCOMPARE(host->plan().archetype, CommandArchetype::LivePanel);
        QVERIFY(!host->canApply());
        QTest::qWait(300);
        QCOMPARE(logged("session/prompt").size(), promptsBefore);   // opening sent nothing
        host->addLiveItem(QStringLiteral("hello world"));
        host->addLiveItem(QStringLiteral("then write tests"));
        QVERIFY(host->canApply());
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(logged("session/prompt").size() >= promptsBefore + 2, 15000);
        QStringList sent;
        for (const auto &o : logged("session/prompt"))
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                sent << b.toObject().value("text").toString();
        QVERIFY(sent.contains("hello world"));
        QVERIFY(sent.contains("then write tests"));
        QVERIFY(sent.indexOf("hello world") < sent.indexOf("then write tests"));
        for (const QString &s : sent) QVERIFY2(!s.startsWith("/queue"), qPrintable(s));
        QTRY_VERIFY_WITH_TIMEOUT(w->promptQueue().isEmpty(), 10000);
    }

    void goalSubgoalHeartbeatReachHermesCorrectly() {
        // Bugs 002-004 end to end against the 0.23.3-faithful fake.
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto sentTexts = [this]() {
            QStringList out;
            for (const auto &o : logged("session/prompt"))
                for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                    out << b.toObject().value("text").toString();
            return out;
        };
        {
            QScopedPointer<QDialog> d(w->createCommandDialog("goal"));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            w->wireCommandDialog(host);
            QTRY_VERIFY_WITH_TIMEOUT(!host->isBusy(), 10000);
            host->setLiveAction(QStringLiteral("set"));
            host->setTextArgument(QStringLiteral("ship the release"));
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(sentTexts().contains("/goal -- ship the release"), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith("Ready"), 10000);
        }
        {
            QScopedPointer<QDialog> d(w->createCommandDialog("subgoal"));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            w->wireCommandDialog(host);
            QTRY_VERIFY_WITH_TIMEOUT(!host->isBusy(), 10000);
            host->setLiveAction(QStringLiteral("subgoal-add"));
            host->setTextArgument(QStringLiteral("tests pass"));
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            // Kept open and reseeded: the new row is "tests pass", not "add tests pass".
            QTRY_VERIFY_WITH_TIMEOUT(host->liveItems().size() == 1 && !host->isBusy(), 10000);
            QCOMPARE(host->liveItems()[0].name, QString("tests pass"));
            host->setLiveAction(QStringLiteral("subgoal-remove"));
            host->setSelectedValue(QStringLiteral("1"));
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(sentTexts().contains("/subgoal remove 1"), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(host->liveItems().isEmpty() && !host->isBusy(), 10000);
        }
        {
            QScopedPointer<QDialog> d(w->createCommandDialog("heartbeat"));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            host->show();
            w->wireCommandDialog(host);
            QTRY_VERIFY_WITH_TIMEOUT(!host->isBusy(), 10000);
            host->setLiveAction(QStringLiteral("set"));
            host->setIntervalText(QStringLiteral("1h"));
            host->setTextArgument(QStringLiteral("ping"));
            const int before = sentTexts().size();
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);   // review
            QVERIFY(host->isReviewingChanges());
            QTest::mouseClick(host->cancelButton(), Qt::LeftButton); // Back: nothing sent
            QTest::qWait(300);
            QCOMPARE(sentTexts().size(), before);
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);   // Confirm change
            QTRY_VERIFY_WITH_TIMEOUT(sentTexts().contains("/heartbeat every 1h ping"), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(sentTexts().contains("/heartbeat status") && !host->isBusy(), 10000);
            auto *status = host->findChild<QLabel *>(QStringLiteral("commandLiveStatus"));
            QVERIFY(status && status->text().contains("every 1h"));
        }
    }

    // A command-dialog seed and /commands discovery share the quiet channel.
    // Each response must go to its requester: the Goal panel must not show a
    // commands page, and discovery must still finish.
    void branchForksThroughAcp() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        if (!w->client()->canForkSessions()) QSKIP("fake agent built without sessionCapabilities.fork");
        const QString parent = w->client()->sessionId();
        QScopedPointer<QDialog> d(w->createCommandDialog("branch"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        w->wireCommandDialog(host);
        host->setTextArgument(QStringLiteral("explore"));
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(logged("session/fork").size(), 1, 10000);
        QCOMPARE(logged("session/fork")[0].value("params").toObject().value("sessionId").toString(), parent);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->sessionId() == QLatin1String("S-fork-1"), 10000);
        QTRY_VERIFY_WITH_TIMEOUT([&]() {
            for (const auto &o : logged("session/prompt"))
                for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                    if (b.toObject().value("text").toString() == QLatin1String("/title explore")) return true;
            return false;
        }(), 10000);
        // No /branch slash was sent: Hermes 0.23 refuses it over ACP.
        for (const auto &o : logged("session/prompt"))
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                QVERIFY(!b.toObject().value("text").toString().startsWith("/branch"));
    }

    void refusalKeepsDialogOpenWithReason() {
        // 006: "(._.) No user message found to undo." is an end_turn reply, not
        // an RPC error; the dialog must show it and not close as if it worked.
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QScopedPointer<QDialog> d(w->createCommandDialog("undo"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        if (host->isReviewingChanges()) QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!host->errorText().isEmpty(), 10000);
        QVERIFY2(host->errorText().contains("No user message found"), qPrintable(host->errorText()));
        QVERIFY(host->isVisible());
        QVERIFY(host->result() != QDialog::Accepted);
    }

    void unlistedNativeDialogsAreReachable() {
        // 008: dialogs whose command this Hermes doesn't list are still in the menus and palette.
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QStringList missing;
        for (const QString &n : {QStringLiteral("export"), QStringLiteral("import"), QStringLiteral("skills"),
                                 QStringLiteral("snapshot"), QStringLiteral("cron")})
            if (!w->catalog()->contains(n)) missing << n;
        if (missing.isEmpty()) QSKIP("fake catalog lists every native command");
        for (const QString &n : missing) {
            bool inMenu = false;
            for (QAction *top : w->menuBar()->actions())
                if (top->menu() && findCommand(top->menu(), n)) inMenu = true;
            QVERIFY2(inMenu, qPrintable("not in menus: " + n));
            bool inPalette = false;
            for (const auto &p : w->palette()->actions()) if (p.id == QLatin1Char('/') + n) inPalette = true;
            QVERIFY2(inPalette, qPrintable("not in palette: " + n));
        }
    }

    void typedSlashCommandOpensItsDialog() {
        // 013: a pasted "/usage" opens the Usage dialog instead of going to chat.
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        const int before = 0;
        bool sawDialog = false;
        QString title;
        QTimer::singleShot(300, [&]() {
            for (QWidget *t : QApplication::topLevelWidgets())
                if (auto *d = qobject_cast<QDialog *>(t); d && d->isVisible()) {
                    sawDialog = true;
                    title = d->windowTitle();
                    d->reject();
                }
        });
        emit w->chat()->promptSubmitted(QStringLiteral("/usage"));
        QTRY_VERIFY_WITH_TIMEOUT(sawDialog, 5000);
        QVERIFY2(title.contains("Usage", Qt::CaseInsensitive), qPrintable(title));
        Q_UNUSED(before);   // opening the dialog seeds it with a quiet /usage, which is fine
        // A path is not a command.
        QVERIFY(!w->openDialogForTypedCommand(QStringLiteral("/usr/bin/env")));
        QVERIFY(!w->openDialogForTypedCommand(QStringLiteral("hello /usage")));
    }

    void midTextSlashIsTyped() {
        // 014
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto *input = w->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setFocus();
        QTest::keyClicks(input, "see http:");
        QTest::keyClick(input, Qt::Key_Slash);
        QTest::keyClicks(input, "/x");
        QCOMPARE(input->toPlainText(), QString("see http://x"));
        QTest::keyClicks(input, " and");
        QTest::keyClick(input, Qt::Key_Slash);
        QCOMPARE(input->toPlainText(), QString("see http://x and/"));
    }

    void skillsMarketplaceUsesTheCli() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QScopedPointer<QDialog> d(w->createCommandDialog("skills"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        w->wireCommandDialog(host);
        host->setLiveAction(QStringLiteral("search"));
        host->setTextArgument(QStringLiteral("web search"));
        QTRY_VERIFY_WITH_TIMEOUT(!host->isBusy(), 10000);
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        if (host->isReviewingChanges()) QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTest::qWait(3000);
        QTRY_VERIFY_WITH_TIMEOUT(host->liveItems().size() == 1, 15000);
        QCOMPARE(host->liveItems()[0].value, QString("official/research/parallel-cli"));
        host->setSelectedValue(QStringLiteral("official/research/parallel-cli"));
        host->setLiveAction(QStringLiteral("inspect"));
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(liveBody(host).contains("Identifier: official/research/parallel-cli"), 15000);
        QStringList cli;
        QFile f(m_log);
        QVERIFY(f.open(QIODevice::ReadOnly));
        for (const auto &line : f.readAll().split('\n')) {
            const auto o = QJsonDocument::fromJson(line).object();
            if (o.contains("cli")) {
                QStringList a;
                for (const auto &v : o.value("cli").toArray()) a << v.toString();
                cli << a.join(QLatin1Char(' '));
            }
        }
        QVERIFY(cli.contains("skills search web search --json --limit 25"));
        QVERIFY(cli.contains("skills inspect official/research/parallel-cli"));
    }

    void profileExportUsesTheCli() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QScopedPointer<QDialog> d(w->createCommandDialog("export"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        const QString out = m_dir.filePath(QStringLiteral("work.tar.gz"));
        host->setProfileName(QStringLiteral("work"));
        host->setArchivePath(out);
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(out), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 5000);
        for (const auto &o : logged("session/prompt"))
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                QVERIFY(!b.toObject().value("text").toString().startsWith("/export"));
    }

    void commandSeedDoesNotIngestDiscoveryPages() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(QTest::qWaitFor([&]() {
            return w->stateText().startsWith("Connected") || w->client()->isReady();
        }, 15000));
        if (!w->client()->isReady()) w->startNewSession();
        QVERIFY(QTest::qWaitFor([&]() { return w->client()->isReady(); }, 15000));

        w->refreshCommands();
        QScopedPointer<QDialog> d(w->createCommandDialog("goal"));
        auto *host = qobject_cast<CommandHostDialog *>(d.data());
        QVERIFY(host);
        w->seedCommandDialog(host);

        QVERIFY(QTest::qWaitFor([&]() {
            auto *status = host->findChild<QLabel *>(QStringLiteral("commandLiveStatus"));
            return status && !status->text().isEmpty()
                && status->text() != QStringLiteral("Loading…");
        }, 15000));

        QString shown;
        if (auto *status = host->findChild<QLabel *>(QStringLiteral("commandLiveStatus")))
            shown += status->text();
        for (auto *body : host->findChildren<QPlainTextEdit *>())
            shown += QLatin1Char('\n') + body->toPlainText();
        QVERIFY2(!shown.contains(QStringLiteral("**Commands**")), qPrintable(shown.left(240)));
        QVERIFY2(!shown.contains(QStringLiteral("total, page")), qPrintable(shown.left(240)));
        QVERIFY(shown.contains(QStringLiteral("goal"), Qt::CaseInsensitive)
                || shown.contains(QStringLiteral("Goal"), Qt::CaseInsensitive)
                || shown.contains(QStringLiteral("No active")));

        QVERIFY(QTest::qWaitFor([&]() { return w->catalog()->listingComplete(); }, 15000));
        QVERIFY(!w->catalog()->commands().isEmpty());
    }


    void badExecutableShowsDisconnected() {
        MainWindow::Options o;
        o.executable = m_dir.filePath("does-not-exist/hermes");
        o.centerOnScreen = false;
        MainWindow w(o);
        w.show();
        QTRY_VERIFY_WITH_TIMEOUT(w.chat()->isBannerVisible(), 10000);
        QCOMPARE(w.stateText(), QString("Not connected"));
    }

    void cachedCatalogUsedBeforeDiscovery() {
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QVERIFY(waitDiscovered(w.data()));
        }
        MainWindow::Options o;
        o.executable = m_wrapper;
        o.autoLaunch = false;
        MainWindow w(o);
        QVERIFY2(w.catalog()->count() >= 30, "cached catalog not loaded at startup");
        QVERIFY(findCommand(w.hermesMenu(), "goal"));   // menus built from the cache
    }
};

QTEST_MAIN(MainWindowTest)
#include "test_mainwindow.moc"
