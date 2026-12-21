// Integration tests for the Hermes GUI: the main window driven against the
// scripted ACP agent (fake_hermes_acp.py), offscreen.
#include "mainwindow.h"
#include "chatpane.h"
#include "localproviderpanel.h"
#include "localprovider.h"
#include "providerstate.h"
#include "hermesconfig.h"
#include "hermescli.h"
#include "hermessetup.h"
#include "hermessetupdialog.h"
#include "hostmanager.h"
#include "workspacepicker.h"
#include "filepicker.h"
#include "commanddialog.h"
#include "commandui.h"
#include "settingsdialog.h"
#include "theme.h"
#include "uiutil.h"
#include "confighistory.h"
#include "fontsettings.h"
#include "spellcheck.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextEdit>
#include <QTextFragment>
#include <QProcess>
#include <QMenuBar>
#include <QPushButton>
#include <QSet>
#include <QSpinBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QStatusBar>
#include <QAbstractButton>
#include <QMessageBox>
#include <QSettings>
#include <QTemporaryDir>
#include <QToolBar>
#include <QToolButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QtTest>

#ifndef FAKE_ACP_SCRIPT
#error "FAKE_ACP_SCRIPT must point at tests/fake_hermes_acp.py"
#endif

namespace {

QByteArray readAllBytes(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QByteArray();
    return f.readAll();
}

static QVariantMap settingsSnapshot() {
    QSettings s;
    s.sync();
    QVariantMap m;
    for (const QString &k : s.allKeys()) m.insert(k, s.value(k));
    return m;
}

// Saves/restores the QSettings keys, live appearance and Hermes config a
// Settings-dialog test touches, so tests stay independent.
struct SettingsTestState {
    QStringList keys = {
        QStringLiteral("appearance/theme"), QStringLiteral("appearance/scale"),
        QStringLiteral("fonts/chat"), QStringLiteral("fonts/thinking"), QStringLiteral("fonts/tool"),
        QStringLiteral("hermes/autoRestart"), QStringLiteral("hermes/executable"),
        QStringLiteral("spellcheck/enabled"), QStringLiteral("hosts/profiles"),
        QStringLiteral("hosts/active"),
    };
    QHash<QString, QVariant> saved;
    QSet<QString> had;
    Theme::Mode themeMode;
    double themeScale;
    int chat = 16, thinking = 15, tool = 13;
    QString hermesCfg;
    QByteArray hermesCfgBefore;
    bool hermesCfgHad = false;

    SettingsTestState() {
        QSettings s;
        for (const QString &k : keys) {
            had.insert(k);
            if (s.contains(k)) saved.insert(k, s.value(k));
        }
        themeMode = Theme::instance().mode();
        themeScale = Theme::instance().scale();
        FontSettings f;
        chat = f.chatPx();
        thinking = f.thinkingPx();
        tool = f.toolPx();
        hermesCfg = QDir(QString::fromLocal8Bit(qgetenv("HERMES_HOME"))).filePath(QStringLiteral("config.yaml"));
        hermesCfgHad = QFileInfo::exists(hermesCfg);
        if (hermesCfgHad) hermesCfgBefore = readAllBytes(hermesCfg);
    }

    ~SettingsTestState() {
        QSettings s;
        for (const QString &k : keys) {
            if (had.contains(k) && saved.contains(k)) s.setValue(k, saved.value(k));
            else s.remove(k);
        }
        s.sync();
        Theme::instance().applyState(themeMode, themeScale);
        FontSettings f;
        f.applyValues(chat, thinking, tool);
        if (hermesCfgHad) {
            QFile out(hermesCfg);
            if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) out.write(hermesCfgBefore);
        } else {
            QFile::remove(hermesCfg);
        }
        SettingsDialog::setDiscardConfirmHandler({});
    }
};

// Seed a known, isolated baseline and initialise config history so a save
// produces exactly one new commit.
int seedSettingsBaseline(const QString &hermesHome, const QString &hermesCfg) {
    QDir().mkpath(hermesHome);
    QDir().mkpath(QFileInfo(hermesCfg).absolutePath());
    {
        QFile cfg(hermesCfg);
        if (!cfg.open(QIODevice::WriteOnly | QIODevice::Truncate)) return -1;
        cfg.write("model:\n  provider: custom\n  default: settings-test-model\n");
    }
    QSettings s;
    s.setValue(QStringLiteral("appearance/theme"), QStringLiteral("light"));
    s.setValue(QStringLiteral("appearance/scale"), 1.0);
    s.setValue(QStringLiteral("fonts/chat"), 18);
    s.setValue(QStringLiteral("fonts/thinking"), 16);
    s.setValue(QStringLiteral("fonts/tool"), 14);
    s.setValue(QStringLiteral("hermes/autoRestart"), true);
    s.remove(QStringLiteral("hermes/executable"));
    s.setValue(QStringLiteral("spellcheck/enabled"), true);
    s.sync();
    HostProfile host;
    host.id = QStringLiteral("host01");
    host.label = QStringLiteral("alice");
    host.destination = QStringLiteral("alice@example");
    HostManager::writeSettings({HostManager::localProfile(), host},
                               QString::fromLatin1(HostManager::localId()));
    Theme::instance().applyState(Theme::Mode::Light, 1.0);
    FontSettings f;
    f.applyValues(18, 16, 14);
    ConfigHistory::instance().ensureInitialized();
    ConfigHistory::instance().snapshot(QStringLiteral("settings dialog test baseline"), false);
    return ConfigHistory::instance().history().size();
}

} // namespace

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
    void writeExecutable(const QString &path, const QString &contents) {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(contents.toUtf8());
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    static QString chatText(MainWindow *w) {
        QString out;
        for (auto *b : w->chat()->findChildren<ChatBlock *>()) out += b->plainText() + QLatin1Char('\n');
        return out;
    }
    static int countOf(const QString &haystack, const QString &needle) {
        int n = 0;
        for (int pos = 0; (pos = haystack.indexOf(needle, pos)) >= 0; pos += needle.size()) ++n;
        return n;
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
    static bool idle(MainWindow *w) {
        return w && w->client() && !w->client()->isBusy() && !w->client()->hasQuietWork();
    }
    static QString promptText(const QJsonObject &o) {
        QString t;
        for (const QJsonValue &b : o.value("params").toObject().value("prompt").toArray())
            t += b.toObject().value("text").toString();
        return t;
    }
    static bool selectInEdit(QTextEdit *body, const QString &needle) {
        if (!body) return false;
        const QString full = body->toPlainText();
        const int pos = full.indexOf(needle);
        if (pos < 0) return false;
        // Clear any previous selection first so re-selecting the same range
        // still emits selectionChanged (a real user clicks/drags again).
        QTextCursor clear(body->document());
        clear.setPosition(0);
        body->setTextCursor(clear);
        QTextCursor c(body->document());
        c.setPosition(pos);
        c.setPosition(pos + needle.size(), QTextCursor::KeepAnchor);
        body->setTextCursor(c);
        return body->textCursor().selectedText() == needle;
    }
    // Find a viewport point that lies on the rendered anchor `href`.
    static QPoint linkPoint(QTextEdit *body, const QString &href) {
        if (!body) return QPoint();
        QTextDocument *doc = body->document();
        for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
            for (auto it = b.begin(); !it.atEnd(); ++it) {
                const QTextFragment f = it.fragment();
                if (!f.isValid() || !f.charFormat().isAnchor()) continue;
                if (f.charFormat().anchorHref() != href) continue;
                QTextCursor c(doc);
                c.setPosition(f.position());
                const QRect r = body->cursorRect(c);
                const int maxX = qMin(body->viewport()->width() - 1, r.left() + f.text().size() * 20 + 40);
                for (int dx = 1; r.left() + dx <= maxX; dx += 2) {
                    for (int dy = qMax(0, r.height() / 2 - 2); dy <= r.height(); dy += 2) {
                        const QPoint p(r.left() + dx, r.top() + dy);
                        if (body->anchorAt(p) == href) return p;
                    }
                }
            }
        }
        return QPoint();
    }
    static QAction *actionByData(QMenu *menu, const QString &data) {
        for (QAction *a : menu->actions())
            if (a->data().toString() == data) return a;
        return nullptr;
    }
    static ChatBlock *findBlock(ChatPane *chat, ChatBlock::Kind kind, const QString &needle) {
        const QList<ChatBlock *> all = chat->blocks();
        for (int i = all.size() - 1; i >= 0; --i) {
            ChatBlock *b = all.at(i);
            if (b->kind() == kind && b->plainText().contains(needle)) return b;
        }
        return nullptr;
    }
    static QString liveBody(QDialog *d) {
        QString out;
        for (auto *t : d->findChildren<QPlainTextEdit *>()) out += t->toPlainText() + QLatin1Char('\n');
        for (auto *t : d->findChildren<QTextEdit *>()) out += t->toPlainText() + QLatin1Char('\n');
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

    static QString tabChatText(MainWindow *w, int index) {
        QString out;
        if (auto *ch = w->tabChat(index))
            for (auto *b : ch->findChildren<ChatBlock *>()) out += b->plainText() + QLatin1Char('\n');
        return out;
    }
    static bool waitTabReady(MainWindow *w, int index) {
        return QTest::qWaitFor([w, index]() {
            AcpClient *c = w->tabClient(index);
            return c && c->isReady();
        }, 15000);
    }
    static void clickMessageBoxButton(const QString &needle) {
        QTimer::singleShot(150, [needle]() {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                auto *box = qobject_cast<QMessageBox *>(t);
                if (!box || !box->isVisible()) continue;
                for (QAbstractButton *b : box->buttons()) {
                    if (b->text().remove(QLatin1Char('&')).contains(needle, Qt::CaseInsensitive)) {
                        b->click();
                        return;
                    }
                }
            }
        });
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        qputenv("XDG_CONFIG_HOME", m_dir.filePath("config").toUtf8());
        qputenv("HERMES_HOME", m_dir.filePath("hermes-home").toUtf8());
        QCoreApplication::setOrganizationName("AnivizaTest");
        QCoreApplication::setApplicationName("ConsiglioMainWindowTest");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        const QString cfgDir = m_dir.filePath(QStringLiteral("config"));
        QDir().mkpath(cfgDir);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, cfgDir);
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, cfgDir);
        m_log = m_dir.filePath("acp.log");
    }
    void init() {
        QFile::remove(m_log);
        writeWrapper();
        CommandCatalog::clearCache();
        QSettings().remove(QStringLiteral("tabs"));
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

    void customProviderModelChoiceSwitchesSession() {
        writeWrapper(QStringLiteral("FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo("model") != nullptr, 5000);
        QComboBox *combo = w->configCombo("model");
        const int lefty = combo->findData("custom:lefty:DeepSeek-V4.1-Flash-1214");
        const int godzilla = combo->findData("custom:godzilla:Qwen4-35B-A3B-ablate2way");
        QVERIFY2(lefty >= 0 && godzilla >= 0, "custom provider choices missing from model picker");
        QVERIFY(combo->itemText(lefty).contains("DeepSeek-V4.1-Flash-1214"));
        QVERIFY(combo->itemText(godzilla).contains("Qwen4-35B-A3B-ablate2way"));

        combo->setCurrentIndex(lefty);
        emit combo->activated(lefty);
        QTRY_VERIFY_WITH_TIMEOUT(!logged("session/set_config_option").isEmpty(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo("model")->currentData().toString(),
                                  QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"), 5000);
        const auto req = logged("session/set_config_option").last().value("params").toObject();
        QCOMPARE(req.value("configId").toString(), QStringLiteral("model"));
        QCOMPARE(req.value("value").toString(), QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
        QCOMPARE(req.value("sessionId").toString(), w->client()->sessionId());

        combo = w->configCombo("model");
        const int godzillaNow = combo->findData("custom:godzilla:Qwen4-35B-A3B-ablate2way");
        QVERIFY(godzillaNow >= 0);
        const int before = logged("session/set_config_option").size();
        combo->setCurrentIndex(godzillaNow);
        emit combo->activated(godzillaNow);
        QTRY_VERIFY_WITH_TIMEOUT(logged("session/set_config_option").size() > before, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo("model")->currentData().toString(),
                                  QStringLiteral("custom:godzilla:Qwen4-35B-A3B-ablate2way"), 5000);
        const auto req2 = logged("session/set_config_option").last().value("params").toObject();
        QCOMPARE(req2.value("value").toString(), QStringLiteral("custom:godzilla:Qwen4-35B-A3B-ablate2way"));
    }

    void customProviderModelGuardPermissionAllowsSwitch() {
        writeWrapper(QStringLiteral("FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_MODEL_GUARD=1 "
                                    "FAKE_ACP_MODEL_GUARD_ALIAS_SID=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo("model") != nullptr, 5000);
        QComboBox *combo = w->configCombo("model");
        const int lefty = combo->findData("custom:lefty:DeepSeek-V4.1-Flash-1214");
        QVERIFY(lefty >= 0);
        combo->setCurrentIndex(lefty);
        emit combo->activated(lefty);
        QDialog *perm = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((perm = [&]() -> QDialog * {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                if (auto *d = qobject_cast<QDialog *>(t);
                    d && d->isVisible() && d->objectName() == QLatin1String("permissionDialog"))
                    return d;
            }
            return nullptr;
        }()) != nullptr, 5000);
        QPushButton *allow = nullptr;
        for (auto *b : perm->findChildren<QPushButton *>())
            if (b->property("acpOptionId").toString() == QLatin1String("allow_once")) allow = b;
        QVERIFY2(allow, "model confirmation dialog has no allow_once choice");
        QSignalSpy succeeded(w->client(), &AcpClient::configChangeSucceeded);
        QSignalSpy failed(w->client(), &AcpClient::configChangeFailed);
        QTest::mouseClick(allow, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(succeeded.count() == 1, 5000);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(w->configCombo("model")->currentData().toString(),
                 QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
        QVERIFY2(!logged("session/set_model").size(), "confirmed set_config_option should not need fallback");
    }

    void customProviderModelGuardPermissionDenyRollsBack() {
        writeWrapper(QStringLiteral("FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_MODEL_GUARD=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo("model") != nullptr, 5000);
        QComboBox *combo = w->configCombo("model");
        const int lefty = combo->findData("custom:lefty:DeepSeek-V4.1-Flash-1214");
        QVERIFY(lefty >= 0);
        combo->setCurrentIndex(lefty);
        emit combo->activated(lefty);
        QDialog *perm = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((perm = [&]() -> QDialog * {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                if (auto *d = qobject_cast<QDialog *>(t);
                    d && d->isVisible() && d->objectName() == QLatin1String("permissionDialog"))
                    return d;
            }
            return nullptr;
        }()) != nullptr, 5000);
        QPushButton *deny = nullptr;
        for (auto *b : perm->findChildren<QPushButton *>())
            if (b->property("acpOptionId").toString() == QLatin1String("deny")) deny = b;
        QVERIFY2(deny, "model confirmation dialog has no deny choice");
        QSignalSpy failed(w->client(), &AcpClient::configChangeFailed);
        QTest::mouseClick(deny, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(failed.count() == 1, 5000);
        QCOMPARE(failed.first().at(0).toString(), QStringLiteral("model"));
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo("model")->currentData().toString(),
                                  QStringLiteral("fake/model"), 5000);
    }

    void customProviderModelSwitchFallsBackToSetModel() {
        writeWrapper(QStringLiteral("FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_MODEL_SET_CONFIG_UNSUPPORTED=1 "
                                    "FAKE_ACP_ECHO_CONFIG_OPTIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo("model") != nullptr, 5000);
        QComboBox *combo = w->configCombo("model");
        const int lefty = combo->findData("custom:lefty:DeepSeek-V4.1-Flash-1214");
        QVERIFY(lefty >= 0);
        QSignalSpy succeeded(w->client(), &AcpClient::configChangeSucceeded);
        QSignalSpy failed(w->client(), &AcpClient::configChangeFailed);
        combo->setCurrentIndex(lefty);
        emit combo->activated(lefty);
        QTRY_VERIFY_WITH_TIMEOUT(succeeded.count() == 1, 5000);
        QCOMPARE(failed.count(), 0);
        QVERIFY(!logged("session/set_config_option").isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!logged("session/set_model").isEmpty(), 5000);
        const auto p = logged("session/set_model").last().value("params").toObject();
        QCOMPARE(p.value("sessionId").toString(), w->client()->sessionId());
        QCOMPARE(p.value("modelId").toString(), QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
        QCOMPARE(w->configCombo("model")->currentData().toString(),
                 QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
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
    // DIAGNOSIS issue 1: with no hermes anywhere, the window says Hermes
    // isn't installed and its Install action opens the setup (not a docs URL).
    void missingHermesOffersInstall() {
        const QByteArray savedPath = qgetenv("PATH"), savedHome = qgetenv("HOME"), savedBin = qgetenv("HERMES_BIN");
        const QString home = m_dir.filePath("empty-home");
        QDir().mkpath(home);
        qputenv("HOME", home.toUtf8());
        qputenv("PATH", m_dir.filePath("no-bin").toUtf8());
        qunsetenv("HERMES_BIN");
        QSettings().remove("hermes/executable");
        HermesSetup::saveChoice(HermesSetup::Choice::Skipped);   // "Skip for now" earlier
        {
            MainWindow::Options o;
            o.centerOnScreen = false;
            MainWindow w(o);
            w.show();
            QTRY_VERIFY_WITH_TIMEOUT(w.chat()->isBannerVisible(), 10000);
            QVERIFY(w.hermesMissing());
            QCOMPARE(w.chat()->bannerTitle(), QStringLiteral("Hermes isn't installed"));
            QPushButton *install = nullptr;
            auto *banner = w.chat()->findChild<QFrame *>(QStringLiteral("banner"));
            QVERIFY(banner);
            for (auto *b : banner->findChildren<QPushButton *>())
                if (b->property("actionId").toString() == "app:install" && !b->isHidden()) install = b;
            QVERIFY2(install, "no Install action on the banner");
            QVERIFY(install->property("role").toString() == "primary");
            QTest::mouseClick(install, Qt::LeftButton);
            HermesSetupDialog *dlg = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT((dlg = w.findChild<HermesSetupDialog *>()) && dlg->isVisible(), 5000);
            QVERIFY(dlg->isOptionAvailable(HermesSetupDialog::Option::InstallOfficial));
            dlg->reject();
        }
        qputenv("PATH", savedPath);
        qputenv("HOME", savedHome);
        if (!savedBin.isEmpty()) qputenv("HERMES_BIN", savedBin);
        HermesSetup::reset();
    }

    // DIAGNOSIS issue 2 / QA bug 06: Hermes installed, no provider. The window
    // says so (banner, status, no fake model) instead of "Ready" + a raw
    // -32603, and connecting a local model refreshes the model list without
    // restarting the app.
    // Provider QA BUG-01/04/06/08: "Cloud Provider Setup" runs the command
    // Hermes advertises (`hermes acp --setup`, not `hermes --setup`), with the
    // same hermes and HERMES_HOME as the agent, and reports a failed wizard.
    void cloudProviderSetupRunsAdvertisedCommandAndReportsFailure() {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        QSKIP("Uses $TERMINAL (Linux terminal discovery)");
#else
        const QByteArray savedHome = qgetenv("HERMES_HOME"), savedBin = qgetenv("HERMES_BIN");
        const QByteArray savedTerminal = qgetenv("TERMINAL");
        const QString hh = m_dir.filePath("hh-cloud");
        QDir().mkpath(hh);
        qputenv("HERMES_HOME", hh.toUtf8());
        writeWrapper(QStringLiteral("FAKE_ACP_CONFIG_FILE=1 FAKE_ACP_SETUP_EXIT=2"));
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        const QString record = m_dir.filePath("cloud-terminal.txt");
        const QString stub = m_dir.filePath("stub-terminal");
        {
            QFile f(stub);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            // $TERMINAL -e sh -c <script>: record the script and HERMES_HOME, then run it.
            f.write(QStringLiteral("#!/bin/sh\nshift\nfor a; do last=$a; done\nprintf '%s\\nHERMES_HOME=%s\\n' \"$last\" \"$HERMES_HOME\" >> '%1'\n"
                                   "exec sh -c \"$last\" </dev/null\n").arg(record).toUtf8());
            f.close();
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        }
        qputenv("TERMINAL", stub.toUtf8());
        QStringList shown;
        HermesConfig::setExternalEditConfirmHandler([&](QWidget *, const QString &command, const QString &) {
            shown << command; return true;
        });
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith("Connected") || w->client()->isReady(), 15000);
            if (!w->client()->isReady()) w->startNewSession();
            QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->client()->authMethods().isEmpty(), 5000);
            QVERIFY(w->action(QStringLiteral("app:cloud-provider"))); w->action(QStringLiteral("app:cloud-provider"))->trigger();
            QCOMPARE(shown.size(), 1);
            QCOMPARE(shown.first(), QStringLiteral("hermes acp --setup"));
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(QDir(hh).filePath("wizard-ran.txt")), 10000);
            QFile ran(QDir(hh).filePath("wizard-ran.txt"));
            QVERIFY(ran.open(QIODevice::ReadOnly));
            QCOMPARE(ran.readAll().trimmed(), QByteArray("acp --setup"));
            QFile rec(record);
            QVERIFY(rec.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(rec.readAll());
            QVERIFY2(text.contains(m_wrapper), qPrintable(text));         // BUG-08: the agent's hermes
            QVERIFY2(!text.contains("'--setup'; status"), qPrintable(text));
            QVERIFY2(text.contains("HERMES_HOME=" + hh), qPrintable(text));  // BUG-04
            // The wizard exited 2: say so instead of waiting as if it worked.
            QTRY_VERIFY_WITH_TIMEOUT(w->statusBar()->currentMessage().contains("stopped with an error (exit code 2)"), 10000);
        }
        HermesConfig::setExternalEditConfirmHandler({});
        qputenv("TERMINAL", savedTerminal);
        if (savedHome.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", savedHome);
        if (savedBin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", savedBin);
        writeWrapper();
#endif
    }

    // Provider QA BUG-02: a model served with < 64K context fails the turn;
    // the real reason from Hermes's errors.log is shown, with Restart Agent.
    void smallContextWindowIsExplained() {
        const QByteArray savedHome = qgetenv("HERMES_HOME"), savedBin = qgetenv("HERMES_BIN");
        const QString hh = m_dir.filePath("hh-smallctx");
        QDir().mkpath(hh + "/logs");
        qputenv("HERMES_HOME", hh.toUtf8());
        writeWrapper(QStringLiteral("FAKE_ACP_CONFIG_FILE=1"));
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        {
            QFile cfg(hh + "/config.yaml");
            QVERIFY(cfg.open(QIODevice::WriteOnly));
            cfg.write("model.provider: custom\nmodel.default: qwen-test\nmodel.base_url: http://127.0.0.1:9/v1\n");
        }
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith("Connected") || w->client()->isReady(), 15000);
            if (!w->client()->isReady()) w->startNewSession();
            QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
            QFile log(hh + "/logs/errors.log");
            QVERIFY(log.open(QIODevice::WriteOnly | QIODevice::Append));
            log.write("ValueError: Model qwen-test has a context window of 32,768 tokens, which is below the "
                      "minimum 64,000 required by Hermes Agent.\n");
            log.close();
            QVERIFY(w->client()->sendPrompt(QStringLiteral("hello")));
            QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains("32,768-token context window"), 10000);
            QVERIFY(chatText(w.data()).contains("restart the agent"));
            QTRY_COMPARE_WITH_TIMEOUT(w->chat()->bannerTitle(), QStringLiteral("The model server isn't usable yet"), 5000);
        }
        if (savedHome.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", savedHome);
        if (savedBin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", savedBin);
        writeWrapper();
    }

    void unconfiguredHermesGuidesToAProvider() {
        const QByteArray savedHome = qgetenv("HERMES_HOME"), savedBin = qgetenv("HERMES_BIN");
        const QString hh = m_dir.filePath("hh-unconfigured");
        QDir().mkpath(hh);
        qputenv("HERMES_HOME", hh.toUtf8());
        writeWrapper(QStringLiteral("FAKE_ACP_CONFIG_FILE=1"));
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith("Connected") || w->client()->isReady(), 15000);
            if (!w->client()->isReady()) w->startNewSession();
            QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(w->noProvider(), 10000);
            QTRY_COMPARE_WITH_TIMEOUT(w->chat()->bannerTitle(), QStringLiteral("Hermes has no model yet"), 5000);
            QVERIFY(w->chat()->isBannerVisible());
            QCOMPARE(w->stateText().section(QStringLiteral(" · Hermes"), 0, 0), QStringLiteral("Ready · no model"));
            QVERIFY(!w->configCombo("model"));
            auto *label = w->findChild<QLabel *>(QStringLiteral("statusModel"));
            QVERIFY(label);
            QCOMPARE(label->text(), QStringLiteral("No model"));
            // A prompt gets Hermes's own explanation and a plain sentence, not "ACP error -32603".
            QVERIFY(w->client()->sendPrompt(QStringLiteral("hello")));
            QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains("Hermes couldn't complete this request."), 10000);
            QVERIFY(chatText(w.data()).contains("not connected to any AI provider"));
            QVERIFY2(!chatText(w.data()).contains("-32603"), qPrintable(chatText(w.data())));
            QVERIFY(!chatText(w.data()).contains("ACP error"));
            // Connect a model (confirmed write), as the provider dialog does.
            HermesConfig::setConfirmHandler([](QWidget *, const QList<HermesConfig::Change> &, const QString &) { return true; });
            bool done = false;
            HermesConfig::Result result;
            HermesConfig::apply(LocalProvider::hermesSettings("http://127.0.0.1:18791/v1", "qwen-test"), w.data(),
                                [&](const HermesConfig::Result &r) { result = r; done = true; });
            QTRY_VERIFY_WITH_TIMEOUT(done, 15000);
            HermesConfig::setConfirmHandler({});
            QCOMPARE(result.outcome, HermesConfig::Outcome::Applied);
            LocalProviderDialog *dlg = w->openProviderSetup();
            QVERIFY(dlg);
            emit dlg->applied(QStringLiteral("qwen-test"), QStringLiteral("http://127.0.0.1:18791/v1"));
            dlg->close();
            QTRY_VERIFY_WITH_TIMEOUT(w->configCombo("model") != nullptr, 10000);
            QCOMPARE(w->configCombo("model")->currentData().toString(), QStringLiteral("qwen-test"));
            QVERIFY(!w->noProvider());
            QVERIFY(w->chat()->bannerTitle() != QStringLiteral("Hermes has no model yet") || !w->chat()->isBannerVisible());
            QTRY_VERIFY2_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready"))
                                      && !w->stateText().contains(QStringLiteral("no model")),
                                      qPrintable(w->stateText()), 5000);
        }
        if (savedHome.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", savedHome);
        if (savedBin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", savedBin);
        writeWrapper();
    }

    // ── Multi-session tabs ───────────────────────────────────────────────
    void tabsStreamInBackgroundAndPreserveState() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QCOMPARE(w->tabCount(), 1);   // the first session reused the initial tab
        QVERIFY(!w->tabClient(0)->sessionId().isEmpty());

        QVERIFY(w->newTab());
        QCOMPARE(w->tabCount(), 2);
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        QVERIFY(w->tabClient(1) != w->tabClient(0));
        QVERIFY(w->tabChat(1) != w->tabChat(0));
        // Each tab owns its own hermes acp process, so its own session id.
        QVERIFY(w->tabClient(1)->sessionId() != w->tabClient(0)->sessionId());

        ChatPane *chatOne = w->tabChat(1);
        QVERIFY(w->runCommand(QStringLiteral("slowstream")));
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(QStringLiteral("part one")), 5000);
        chatOne->setComposerText(QStringLiteral("draft for tab two"));

        // Switch away mid-turn; the hidden pane stays mounted and keeps streaming.
        w->activateTab(0);
        QCOMPARE(w->activeTabIndex(), 0);
        QCOMPARE(w->chat(), w->tabChat(0));
        QCOMPARE(w->client(), w->tabClient(0));
        QVERIFY(chatOne->isHidden());
        w->chat()->setComposerText(QStringLiteral("draft for tab one"));
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(QStringLiteral("part five")), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(1), QStringLiteral("ok"), 8000);
        QVERIFY(!w->tabClient(1)->isBusy());
        QVERIFY(!tabChatText(w.data(), 0).contains(QStringLiteral("part one")));
        QCOMPARE(w->tabChat(0)->composerText(), QStringLiteral("draft for tab one"));

        // Coming back preserves the transcript, the draft, and the same pane.
        w->activateTab(1);
        QCOMPARE(w->tabChat(1), chatOne);
        QVERIFY(!chatOne->isHidden());
        QVERIFY(tabChatText(w.data(), 1).contains(QStringLiteral("part five")));
        QCOMPARE(chatOne->composerText(), QStringLiteral("draft for tab two"));

        // Toolbar config pickers follow the active tab (separate agent configs).
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        QComboBox *combo = w->configCombo(QStringLiteral("reasoning_effort"));
        QVERIFY(combo);
        const int high = combo->findData(QStringLiteral("high"));
        QVERIFY(high >= 0);
        combo->setCurrentIndex(high);
        emit combo->activated(high);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort"))->currentData().toString(),
                                  QStringLiteral("high"), 5000);
        w->activateTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        QCOMPARE(w->configCombo(QStringLiteral("reasoning_effort"))->currentData().toString(),
                 QStringLiteral("medium"));
        w->activateTab(1);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort"))->currentData().toString(),
                                  QStringLiteral("high"), 5000);
    }

    void resumeFromRailOpensOrReusesTab() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_SESSIONS=many FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        const int before = w->tabCount();
        emit w->rail()->resumeRequested(QStringLiteral("S-h1"), QStringLiteral("/tmp"));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabCount(), before + 1, 5000);
        const int idx = w->activeTabIndex();
        QVERIFY(waitTabReady(w.data(), idx));
        QCOMPARE(w->tabClient(idx)->sessionId(), QStringLiteral("S-h1"));
        // Resuming a session that is already open switches to its tab.
        emit w->rail()->resumeRequested(QStringLiteral("S-h1"), QStringLiteral("/tmp"));
        QTest::qWait(300);
        QCOMPARE(w->tabCount(), before + 1);
        QCOMPARE(w->activeTabIndex(), idx);
    }

    void closingBusyTabAsksAndKeepsOtherTabs() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->tabCount(), 2);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        const QString tabOneText = tabChatText(w.data(), 0);
        QVERIFY(w->runCommand(QStringLiteral("slow")));
        QTRY_VERIFY_WITH_TIMEOUT(w->action(QStringLiteral("app:stop"))->isEnabled(), 8000);

        // Cancel: the tab stays open and keeps its turn.
        clickMessageBoxButton(QStringLiteral("Cancel"));
        QCOMPARE(w->closeTab(1), false);
        QTest::qWait(150);
        QCOMPARE(w->tabCount(), 2);
        QCOMPARE(w->activeTabIndex(), 1);
        // Stop & Close: tab 2 closes, cancelling its turn; tab 1 is untouched.
        clickMessageBoxButton(QStringLiteral("Stop"));
        QCOMPARE(w->closeTab(1), true);
        QCOMPARE(w->tabCount(), 1);
        QCOMPARE(w->activeTabIndex(), 0);
        QCOMPARE(tabChatText(w.data(), 0), tabOneText);
        QVERIFY(w->client());
        QVERIFY(w->chat());
    }

    void tabShortcutsAndCloseLastTab() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QCOMPARE(w->action(QStringLiteral("app:new-tab"))->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_T));
        QCOMPARE(w->action(QStringLiteral("app:close-tab"))->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_W));
        QCOMPARE(w->action(QStringLiteral("app:next-tab"))->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_Tab));
        QCOMPARE(w->action(QStringLiteral("app:tab-1"))->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_1));
        QCOMPARE(w->action(QStringLiteral("app:tab-9"))->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_9));
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 2));
        QCOMPARE(w->tabCount(), 3);
        w->action(QStringLiteral("app:tab-1"))->trigger();
        QCOMPARE(w->activeTabIndex(), 0);
        w->action(QStringLiteral("app:next-tab"))->trigger();
        QCOMPARE(w->activeTabIndex(), 1);
        w->action(QStringLiteral("app:prev-tab"))->trigger();
        QCOMPARE(w->activeTabIndex(), 0);
        w->action(QStringLiteral("app:tab-2"))->trigger();
        QCOMPARE(w->activeTabIndex(), 1);
        w->action(QStringLiteral("app:tab-9"))->trigger();
        QCOMPARE(w->activeTabIndex(), 1);   // no ninth tab: ignored
        for (int i = 0; i < w->tabCount(); ++i) {
            QWidget *btn = w->tabButton(i);
            QVERIFY(btn);
            QVERIFY(!btn->toolTip().isEmpty());
            QVERIFY(!btn->accessibleName().isEmpty());
            auto *close = btn->findChild<QToolButton *>(QStringLiteral("tabClose"));
            QVERIFY(close);
            QVERIFY(close->width() >= Theme::instance().px(28));
            QVERIFY(!close->toolTip().isEmpty());
            QVERIFY(!close->accessibleName().isEmpty());
        }
        // Closing the last tab closes the window gracefully.
        while (w->tabCount() > 1) QVERIFY(w->closeTab(w->tabCount() - 1));
        QCOMPARE(w->tabCount(), 1);
        QVERIFY(w->closeTab(0));
        QVERIFY(!w->isVisible());
    }

    void backgroundTabPermissionRoutesToOwningClient() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        QVERIFY(w->runCommand(QStringLiteral("permission")));
        // Switch away before the approval request arrives.
        w->activateTab(0);
        QDialog *perm = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((perm = [&]() -> QDialog * {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                if (auto *d = qobject_cast<QDialog *>(t);
                    d && d->isVisible() && d->objectName() == QLatin1String("permissionDialog"))
                    return d;
            }
            return nullptr;
        }()) != nullptr, 8000);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(1), QStringLiteral("warn"), 5000);
        // The active tab's status is not taken over by a background request.
        QVERIFY(!w->stateText().contains(QStringLiteral("approval")));
        QPushButton *allow = nullptr;
        for (auto *b : perm->findChildren<QPushButton *>())
            if (b->property("acpOptionId").toString() == QLatin1String("opt-yes-7f3")) allow = b;
        QVERIFY(allow);
        QTest::mouseClick(allow, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(QStringLiteral("permission:selected/opt-yes-7f3")), 8000);
        QVERIFY(!tabChatText(w.data(), 0).contains(QStringLiteral("permission:selected")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(1), QStringLiteral("ok"), 8000);
    }

    // #129: at 149% interface scale the Settings dialog grows its nav column
    // and font-size steppers instead of clipping labels and values.
    void settingsLayoutFitsAtHighScale() {
        const double oldScale = Theme::instance().scale();
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        SettingsDialog *dlg = w->openSettings(QStringLiteral("appearance"));
        QVERIFY(dlg);
        QTRY_VERIFY_WITH_TIMEOUT(dlg->isVisible(), 3000);
        QTest::qWait(100);
        const int widthAt100 = dlg->width();
        auto *nav = dlg->findChild<QListWidget *>(QStringLiteral("settingsNav"));
        QVERIFY(nav);
        QCOMPARE(nav->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);

        Theme::instance().setScale(1.49);
        QTest::qWait(150);
        QCoreApplication::processEvents();
        QVERIFY2(dlg->width() >= widthAt100, "Settings dialog did not grow with scale");
        QVERIFY(dlg->width() >= dlg->minimumWidth());
        const QFontMetrics fm(nav->font());
        for (int i = 0; i < nav->count(); ++i) {
            const QString text = nav->item(i)->text();
            const int need = fm.horizontalAdvance(text) + nav->iconSize().width() + Theme::instance().px(16);
            QVERIFY2(nav->width() >= need,
                     qPrintable(QStringLiteral("nav clipped %1: width %2 need %3")
                                    .arg(text).arg(nav->width()).arg(need)));
        }
        const QList<QSpinBox *> spins = dlg->findChildren<QSpinBox *>();
        QVERIFY(spins.size() >= 3);
        for (QSpinBox *s : spins) {
            if (s->suffix() != QStringLiteral(" px")) continue;
            QVERIFY2(s->width() >= s->sizeHint().width(),
                     qPrintable(QStringLiteral("spin %1 clipped: width %2 hint %3")
                                    .arg(s->text()).arg(s->width()).arg(s->sizeHint().width())));
            if (QLineEdit *le = s->findChild<QLineEdit *>())
                QVERIFY(le->width() >= QFontMetrics(le->font()).horizontalAdvance(s->text()));
        }
        dlg->close();
        Theme::instance().setScale(oldScale);
        QTest::qWait(50);
    }

    // #146: Update Hermes states what exists, defaults to Cancel, backs up
    // config.yaml/.env only on explicit confirmation, and never updates on
    // cancel.
    void updateHermesProtectsExistingEnvironment() {
        const QString savedOverride = QSettings().value("hermes/executable").toString();
        struct RestoreOverride {
            QString saved;
            ~RestoreOverride() {
                if (saved.isEmpty()) QSettings().remove("hermes/executable");
                else QSettings().setValue("hermes/executable", saved);
            }
        } restore{savedOverride};

        const QString hermesHome = m_dir.filePath("hermes-home");
        QDir(hermesHome).removeRecursively();
        QVERIFY(QDir().mkpath(hermesHome));
        const QString cfgBytes = "model:\n  default: qwen2.5\n";
        const QString envBytes = "OPENROUTER_API_KEY=sk-or-secret\n";
        {
            QFile cfg(QDir(hermesHome).filePath("config.yaml"));
            QVERIFY(cfg.open(QIODevice::WriteOnly | QIODevice::Truncate));
            cfg.write(cfgBytes.toUtf8());
            QFile env(QDir(hermesHome).filePath(".env"));
            QVERIFY(env.open(QIODevice::WriteOnly | QIODevice::Truncate));
            env.write(envBytes.toUtf8());
            QFile db(QDir(hermesHome).filePath("state.db"));
            QVERIFY(db.open(QIODevice::WriteOnly | QIODevice::Truncate));
            db.write(QByteArray(4096, 'x'));
        }
        const QString backups = QDir(hermesHome).filePath("consiglio-backups");
        QDir(backups).removeRecursively();
        QSettings().setValue("hermes/executable", m_wrapper);

        auto sawCli = [this](const QStringList &want) {
            QFile f(m_log);
            if (!f.open(QIODevice::ReadOnly)) return false;
            for (const QByteArray &line : f.readAll().split('\n')) {
                const QJsonObject o = QJsonDocument::fromJson(line).object();
                if (!o.contains(QStringLiteral("cli"))) continue;
                QStringList args;
                for (const auto &v : o.value(QStringLiteral("cli")).toArray()) args << v.toString();
                if (args == want) return true;
            }
            return false;
        };

        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        SettingsDialog *dlg = w->openSettings(QStringLiteral("agent"));
        QVERIFY(dlg);
        QTRY_VERIFY_WITH_TIMEOUT(dlg->isVisible(), 3000);
        auto *updateBtn = dlg->findChild<QPushButton *>(QStringLiteral("settingsUpdateHermes"));
        QVERIFY(updateBtn);
        // The update path emits restartRequested on success; this test checks
        // the confirmation/backup, not the later agent restart.
        QObject::disconnect(dlg, &SettingsDialog::restartRequested, nullptr, nullptr);

        QString capturedText, capturedDefault, capturedAccept;
        auto arm = [&](bool accept) {
            auto *timer = new QTimer(dlg);
            timer->setInterval(20);
            connect(timer, &QTimer::timeout, dlg, [&, timer, accept]() {
                for (QWidget *t : QApplication::topLevelWidgets()) {
                    auto *box = qobject_cast<QMessageBox *>(t);
                    if (!box || !box->isVisible()) continue;
                    capturedText = box->text();
                    if (QAbstractButton *db = box->defaultButton())
                        capturedDefault = db->text().remove(QLatin1Char('&'));
                    QAbstractButton *target = nullptr;
                    if (accept) {
                        for (QAbstractButton *b : box->buttons()) {
                            if (box->buttonRole(b) == QMessageBox::AcceptRole) {
                                target = b;
                                capturedAccept = b->text().remove(QLatin1Char('&'));
                                break;
                            }
                        }
                    } else {
                        target = box->defaultButton() ? box->defaultButton() : box->button(QMessageBox::Cancel);
                    }
                    if (target) {
                        timer->stop();
                        timer->deleteLater();
                        target->click();
                    }
                    return;
                }
            });
            timer->start();
        };

        // Cancel is the safe default: no backup, no update, environment untouched.
        arm(false);
        QTest::mouseClick(updateBtn, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!capturedText.isEmpty(), 5000);
        QVERIFY2(capturedText.contains(m_wrapper), qPrintable(capturedText));
        QVERIFY2(capturedText.contains(QStringLiteral("Hermes Agent v0.23.3")), qPrintable(capturedText));
        QVERIFY2(capturedText.contains(hermesHome), qPrintable(capturedText));
        QVERIFY2(capturedText.contains(QStringLiteral("config.yaml: yes")), qPrintable(capturedText));
        QVERIFY2(capturedText.contains(QStringLiteral(".env (API keys): yes")), qPrintable(capturedText));
        QVERIFY2(capturedText.contains(QStringLiteral("sessions (state.db): yes")), qPrintable(capturedText));
        QVERIFY2(capturedText.contains(QStringLiteral("overwritten")) || capturedText.contains(QStringLiteral("replaced")),
                 qPrintable(capturedText));
        QVERIFY2(capturedText.contains(QStringLiteral("back up")), qPrintable(capturedText));
        QCOMPARE(capturedDefault, QStringLiteral("Cancel"));
        QVERIFY(!QFileInfo::exists(backups));
        QVERIFY(!sawCli({QStringLiteral("update"), QStringLiteral("--yes")}));

        // Explicit confirmation: config.yaml and .env are backed up before the update runs.
        capturedText.clear();
        capturedDefault.clear();
        capturedAccept.clear();
        arm(true);
        QTest::mouseClick(updateBtn, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(sawCli({QStringLiteral("update"), QStringLiteral("--yes")}), 8000);
        QVERIFY2(capturedAccept.contains(QStringLiteral("Back Up")) || capturedAccept.contains(QStringLiteral("Update")),
                 qPrintable(capturedAccept));
        const QDir bdir(backups);
        const QStringList cfgBackups = bdir.entryList({QStringLiteral("config.yaml.consiglio-bak-*")}, QDir::Files);
        const QStringList envBackups = bdir.entryList({QStringLiteral(".env.consiglio-bak-*")},
                                                      QDir::Files | QDir::Hidden);
        QCOMPARE(cfgBackups.size(), 1);
        QCOMPARE(envBackups.size(), 1);
        {
            QFile f(bdir.filePath(cfgBackups.first()));
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromUtf8(f.readAll()), cfgBytes);
            QFile e(bdir.filePath(envBackups.first()));
            QVERIFY(e.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromUtf8(e.readAll()), envBytes);
        }
        auto *out = dlg->findChild<QPlainTextEdit *>(QStringLiteral("settingsCliOutput"));
        QVERIFY(out);
        QTRY_VERIFY_WITH_TIMEOUT(out->toPlainText().contains(QStringLiteral("Backed up config.yaml, .env")), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(out->toPlainText().contains(QStringLiteral("Updated Hermes Agent")), 5000);
        dlg->close();
        QDir(hermesHome).removeRecursively();
    }

    // #132: Hermes > Check for Updates… actually runs `hermes update --check`
    // on the Hermes Agent page instead of only opening Settings.
    void checkForUpdatesMenuRunsHermesCheck() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QAction *a = w->action(QStringLiteral("app:check-updates"));
        QVERIFY(a);
        a->trigger();
        SettingsDialog *dlg = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((dlg = [&]() -> SettingsDialog * {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                auto *s = qobject_cast<SettingsDialog *>(t);
                if (s && s->isVisible() && s->objectName() == QLatin1String("settingsDialog"))
                    return s;
            }
            return nullptr;
        }()) != nullptr, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(dlg->currentPage(), QStringLiteral("agent"), 3000);
        auto *out = dlg->findChild<QPlainTextEdit *>(QStringLiteral("settingsCliOutput"));
        QVERIFY(out);
        QTRY_VERIFY_WITH_TIMEOUT(out->toPlainText().contains(QStringLiteral("Up to date")), 10000);
        bool sawCheck = false;
        QFile f(m_log);
        QVERIFY(f.open(QIODevice::ReadOnly));
        for (const QByteArray &line : f.readAll().split('\n')) {
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (!o.contains(QStringLiteral("cli"))) continue;
            QStringList args;
            for (const auto &v : o.value(QStringLiteral("cli")).toArray()) args << v.toString();
            if (args == QStringList({QStringLiteral("update"), QStringLiteral("--check")})) sawCheck = true;
        }
        QVERIFY2(sawCheck, "menu action did not run `hermes update --check`");
        dlg->close();
    }

    // #128: one Esc on the permission dialog resolves the pending request as a
    // denial, the turn ends promptly and the tab returns to idle.
    void escapeOnPermissionDialogDeniesAndEndsTurn() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand(QStringLiteral("permission")));
        QDialog *perm = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((perm = [&]() -> QDialog * {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                if (auto *d = qobject_cast<QDialog *>(t);
                    d && d->isVisible() && d->objectName() == QLatin1String("permissionDialog"))
                    return d;
            }
            return nullptr;
        }()) != nullptr, 8000);
        QVERIFY(perm->windowModality() != Qt::NonModal);
        QTest::keyClick(perm, Qt::Key_Escape);
        // One Esc is enough: the dialog closes, the agent receives Deny and the
        // turn completes instead of hanging until a second Esc.
        QTRY_VERIFY_WITH_TIMEOUT(!perm->isVisible() || perm->isHidden(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("permission:selected/opt-no")), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->stateText().startsWith(QStringLiteral("Running")), 5000);
        QCOMPARE(w->client()->pendingPermissions().size(), 0);
    }

    // #131: /save exports the transcript locally (Hermes 1.0 refuses /save over
    // ACP), honors Markdown/JSON and Redact secrets, and Cancel writes nothing.
    void saveExportsConversationLocally() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        const QString secret = QStringLiteral("sk-qa0123456789abcdefghij");
        const QString prompt = QStringLiteral("remember the key ") + secret;
        QVERIFY(w->runCommand(prompt));
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("echo:remember the key")), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->stateText().startsWith(QStringLiteral("Running")), 5000);

        QTemporaryDir out;
        QVERIFY(out.isValid());
        const QString mdPath = out.filePath(QStringLiteral("transcript.md"));
        {
            QScopedPointer<QDialog> d(w->createCommandDialog(QStringLiteral("save")));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(host);
            w->wireCommandDialog(host);
            host->setSaveFormat(QStringLiteral("md"));
            host->setSaveFilename(mdPath);
            QVERIFY(host->saveRedact());
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QVERIFY2(!host->isVisible(), qPrintable(host->errorText()));
        }
        QVERIFY2(QFile::exists(mdPath), "Markdown export was not written");
        QFile mf(mdPath);
        QVERIFY(mf.open(QIODevice::ReadOnly));
        const QString md = QString::fromUtf8(mf.readAll());
        mf.close();
        QVERIFY(md.contains(prompt.split(secret).first().trimmed()));
        QVERIFY(md.contains(QStringLiteral("## You")));
        QVERIFY(md.contains(QStringLiteral("## Hermes")));
        QVERIFY(md.contains(QStringLiteral("echo:remember the key")));
        QVERIFY2(!md.contains(secret), "redacted export leaked the API key");
        QVERIFY(md.contains(QString::fromUtf8("••••••••")));

        const QString jsonPath = out.filePath(QStringLiteral("transcript.json"));
        {
            QScopedPointer<QDialog> d(w->createCommandDialog(QStringLiteral("save")));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(host);
            w->wireCommandDialog(host);
            host->setSaveFormat(QStringLiteral("json"));
            host->setSaveFilename(jsonPath);
            if (auto *redact = host->findChild<QCheckBox *>(QStringLiteral("commandSaveRedact")))
                redact->setChecked(false);
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QVERIFY2(!host->isVisible(), qPrintable(host->errorText()));
        }
        QVERIFY(QFile::exists(jsonPath));
        QFile jf(jsonPath);
        QVERIFY(jf.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(jf.readAll()).object();
        jf.close();
        QCOMPARE(root.value(QStringLiteral("format")).toString(), QStringLiteral("consiglio-conversation-v1"));
        const QJsonArray msgs = root.value(QStringLiteral("messages")).toArray();
        QVERIFY(!msgs.isEmpty());
        bool sawPrompt = false;
        for (const auto &v : msgs) {
            const QString text = v.toObject().value(QStringLiteral("text")).toString();
            if (text.contains(secret)) sawPrompt = true;
        }
        QVERIFY2(sawPrompt, "unredacted JSON export lost the transcript");

        const QString cancelPath = out.filePath(QStringLiteral("cancel.md"));
        {
            QScopedPointer<QDialog> d(w->createCommandDialog(QStringLiteral("save")));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(host);
            w->wireCommandDialog(host);
            host->setSaveFilename(cancelPath);
            QTest::mouseClick(host->cancelButton(), Qt::LeftButton);
        }
        QVERIFY(!QFile::exists(cancelPath));

        // The dialog's request is a local export, never the gateway /save.
        QScopedPointer<CommandHostDialog> probe(new CommandHostDialog(
            CommandUi::planFor(QStringLiteral("save")), CommandCatalog::Command()));
        QCOMPARE(probe->applyRequest().method, CommandApply::ExportConversation);
        QCOMPARE(probe->applyRequest().saveFormat, QStringLiteral("md"));
    }

    // ── Tab UX: rename, clarity, persistence ─────────────────────────────
    void tabRenameUsesTitleCommandAndUpdatesLabel() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand(QStringLiteral("/title Original")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Original"), 5000);

        // Right-click menu keeps Close / Close Others / Close All and adds Rename….
        QScopedPointer<QMenu> menu(w->createTabMenu(0));
        QVERIFY(menu);
        QStringList texts;
        for (QAction *a : menu->actions()) if (!a->isSeparator()) texts << a->text();
        QVERIFY2(texts.contains(QStringLiteral("Rename…")), qPrintable(texts.join('|')));
        QVERIFY2(texts.contains(QStringLiteral("Close Tab")), qPrintable(texts.join('|')));
        QVERIFY2(texts.contains(QStringLiteral("Close Other Tabs")), qPrintable(texts.join('|')));
        QVERIFY2(texts.contains(QStringLiteral("Close All Tabs")), qPrintable(texts.join('|')));

        // Double-click opens the real /title command UI, prefilled.
        QString seenPrefill;
        bool answered = false;
        QTimer::singleShot(80, this, [&]() {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 8000) {
                for (QWidget *top : QApplication::topLevelWidgets()) {
                    auto *host = qobject_cast<CommandHostDialog *>(top);
                    if (!host || !host->isVisible() || host->plan().name != QLatin1String("title")) continue;
                    seenPrefill = host->textArgument();
                    host->setTextArgument(QStringLiteral("Renamed tab"));
                    answered = true;
                    QTest::mouseClick(host->saveButton(), Qt::LeftButton);
                    return;
                }
                QTest::qWait(30);
            }
        });
        QWidget *btn = w->tabButton(0);
        QVERIFY(btn);
        QTest::mouseDClick(btn, Qt::LeftButton, Qt::NoModifier, QPoint(btn->width() / 2, btn->height() / 2));
        QVERIFY2(answered, "the /title dialog never opened");
        QCOMPARE(seenPrefill, QStringLiteral("Original"));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Renamed tab"), 8000);
        QVERIFY(w->tabButton(0)->accessibleName().contains(QStringLiteral("Renamed tab")));
        bool loggedTitle = false;
        for (const auto &o : logged(QStringLiteral("session/prompt"))) {
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                if (b.toObject().value("text").toString() == QLatin1String("/title Renamed tab")) loggedTitle = true;
        }
        QVERIFY2(loggedTitle, "rename must go through Hermes /title");
    }

    void backgroundSessionTitleUpdatesItsTabLabel() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        // A title update arriving on a background tab must relabel that tab.
        QVERIFY(w->tabClient(0)->runQuietCommand(QStringLiteral("/title Background notes")) != 0);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Background notes"), 8000);
        QVERIFY(w->tabTitle(1) != QLatin1String("Background notes"));
        // Same for the active tab.
        QVERIFY(w->tabClient(1)->runQuietCommand(QStringLiteral("/title Active notes")) != 0);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(1), QStringLiteral("Active notes"), 8000);
        QCOMPARE(w->tabTitle(0), QStringLiteral("Background notes"));
    }

    void tabStripTooltipsAndStatusDotDescribeState() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand(QStringLiteral("/title Alpha")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Alpha"), 5000);
        QWidget *btn = w->tabButton(0);
        QVERIFY(btn);
        QVERIFY2(btn->toolTip().contains(QStringLiteral("Open session: Alpha")), qPrintable(btn->toolTip()));
        QVERIFY(btn->toolTip().contains(QStringLiteral("click to switch")));
        QVERIFY(btn->toolTip().contains(QString::fromUtf8("× to close")));
        QVERIFY(btn->accessibleName().contains(QStringLiteral("Open session")));
        QVERIFY(btn->accessibleDescription().contains(QStringLiteral("Open session: Alpha")));
        QVERIFY(btn->accessibleDescription().contains(QStringLiteral("click to switch")));
        QCOMPARE(btn->property("active").toBool(), true);
        auto *dot = btn->findChild<QWidget *>(QStringLiteral("statusDot"));
        QVERIFY(dot);
        QVERIFY2(dot->toolTip().contains(QStringLiteral("Idle")), qPrintable(dot->toolTip()));
        QVERIFY(dot->accessibleName().contains(QStringLiteral("Idle")));

        // Working while a turn is in flight.
        QVERIFY(w->runCommand(QStringLiteral("slow")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("busy"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(dot->toolTip().contains(QStringLiteral("Working")), 5000);
        QVERIFY(dot->accessibleName().contains(QStringLiteral("Working")));
        w->action(QStringLiteral("app:stop"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(dot->toolTip().contains(QStringLiteral("Idle")), 5000);

        // Needs approval while an approval prompt is open.
        QVERIFY(w->runCommand(QStringLiteral("permission")));
        QDialog *perm = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((perm = [&]() -> QDialog * {
            for (QWidget *t : QApplication::topLevelWidgets()) {
                if (auto *d = qobject_cast<QDialog *>(t);
                    d && d->isVisible() && d->objectName() == QLatin1String("permissionDialog"))
                    return d;
            }
            return nullptr;
        }()) != nullptr, 8000);
        QTRY_VERIFY_WITH_TIMEOUT(dot->toolTip().contains(QStringLiteral("Needs approval")), 5000);
        QVERIFY(dot->accessibleName().contains(QStringLiteral("Needs approval")));
        perm->reject();
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 8000);

        // New-tab affordance explains itself, and the strip carries a caption.
        QToolButton *plus = w->tabStrip()->findChild<QToolButton *>(QStringLiteral("newTabButton"));
        QVERIFY(plus);
        QCOMPARE(plus->toolTip(), ui::withShortcut(QStringLiteral("New session tab"),
                                                   QKeySequence(Qt::CTRL | Qt::Key_T)));
        QLabel *caption = w->tabStrip()->findChild<QLabel *>(QStringLiteral("tabStripCaption"));
        QVERIFY(caption);
        QCOMPARE(caption->text(), QStringLiteral("Sessions"));

        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        QCOMPARE(w->tabButton(0)->property("active").toBool(), false);
        QCOMPARE(w->tabButton(1)->property("active").toBool(), true);
    }

    void tabsPersistAndRestoreAcrossWindows() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QSettings().remove(QStringLiteral("tabs"));
        QString id0, id1;
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QVERIFY(waitDiscovered(w.data()));
            QVERIFY(w->runCommand(QStringLiteral("/title Alpha")));
            QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Alpha"), 5000);
            id0 = w->tabClient(0)->sessionId();
            QVERIFY(!id0.isEmpty());
            QVERIFY(w->newTab());
            QVERIFY(waitTabReady(w.data(), 1));
            QVERIFY(w->runCommand(QStringLiteral("/title Beta")));
            QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(1), QStringLiteral("Beta"), 5000);
            id1 = w->tabClient(1)->sessionId();
            QVERIFY(id1 != id0);
            w->activateTab(0);
            QCOMPARE(QSettings().value(QStringLiteral("tabs/open")).toStringList(), (QStringList{id0, id1}));
            QCOMPARE(QSettings().value(QStringLiteral("tabs/active")).toInt(), 0);
            w->close();
        }
        QScopedPointer<MainWindow> w2(makeWindow());
        QTRY_COMPARE_WITH_TIMEOUT(w2->tabCount(), 2, 15000);
        // Startup only spawns/resumes the active restored tab; the other tab
        // is a placeholder with its saved title until selected.
        QVERIFY(waitTabReady(w2.data(), 0));
        QCOMPARE(w2->tabClient(0)->sessionId(), id0);
        QCOMPARE(w2->tabTitle(0), QStringLiteral("Alpha"));
        QCOMPARE(w2->tabTitle(1), QStringLiteral("Beta"));
        QVERIFY(w2->tabRestoring(1));
        QVERIFY(w2->tabClient(1)->sessionId().isEmpty());
        QVERIFY(!w2->tabClient(1)->isConnected());
        QCOMPARE(w2->activeTabIndex(), 0);
        QCOMPARE(QSettings().value(QStringLiteral("tabs/open")).toStringList(), (QStringList{id0, id1}));
        QCOMPARE(QSettings().value(QStringLiteral("tabs/active")).toInt(), 0);

        // Selecting the restored background tab spawns and resumes it lazily.
        w2->activateTab(1);
        QVERIFY(waitTabReady(w2.data(), 1));
        QCOMPARE(w2->tabClient(1)->sessionId(), id1);
        QCOMPARE(w2->tabTitle(1), QStringLiteral("Beta"));
        QVERIFY(!w2->tabRestoring(1));
        QCOMPARE(w2->activeTabIndex(), 1);
        QCOMPARE(QSettings().value(QStringLiteral("tabs/active")).toInt(), 1);
    }

    static bool tabButtonFullyVisible(MainWindow *w, int index) {
        QWidget *btn = w->tabButton(index);
        if (!btn || btn->width() <= 0 || btn->height() <= 0) return false;
        auto *scroll = w->tabStrip() ? w->tabStrip()->findChild<QScrollArea *>(QStringLiteral("tabScroll")) : nullptr;
        if (!scroll || !scroll->viewport()) return false;
        const QRect inView(btn->mapTo(scroll->viewport(), QPoint(0, 0)), btn->size());
        return scroll->viewport()->rect().contains(inView);
    }

    // #163: the tab strip scrolls the active tab into view on restore, resize,
    // shortcuts and all other activation paths.
    void restoredActiveTabScrolledIntoView() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        const int count = 13;
        QStringList ids, cwds, titles;
        for (int i = 0; i < count; ++i) {
            ids << QStringLiteral("S-tab%1").arg(i);
            cwds << QStringLiteral("/tmp");
            titles << QStringLiteral("Restored session %1").arg(i + 1);
        }
        QSettings s;
        s.remove(QStringLiteral("tabs"));
        s.setValue(QStringLiteral("tabs/open"), ids);
        s.setValue(QStringLiteral("tabs/cwds"), cwds);
        s.setValue(QStringLiteral("tabs/titles"), titles);
        s.setValue(QStringLiteral("tabs/active"), count - 1);

        QScopedPointer<MainWindow> w(makeWindow());
        QTRY_VERIFY_WITH_TIMEOUT(w->tabCount() == count && w->activeTabIndex() == count - 1, 15000);
        auto *scroll = w->tabStrip()->findChild<QScrollArea *>(QStringLiteral("tabScroll"));
        QVERIFY(scroll && scroll->viewport());
        QVERIFY2(scroll->horizontalScrollBar()->maximum() > 0,
                 "test setup needs more tabs than fit in the strip");
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);
        QCOMPARE(w->tabButton(count - 1)->property("active").toBool(), true);

        // Wide and narrow window sizes keep the active tab fully visible.
        w->resize(1920, 1080);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);
        w->resize(720, 480);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);
        w->resize(1280, 820);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);
        // Strip caption and + button stay in place at the narrow size too.
        w->resize(720, 480);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);
        auto *caption = w->tabStrip()->findChild<QLabel *>(QStringLiteral("tabStripCaption"));
        auto *plus = w->tabStrip()->findChild<QToolButton *>(QStringLiteral("newTabButton"));
        QVERIFY(caption && caption->isVisible());
        QVERIFY(plus && plus->isVisible());
        w->resize(1280, 820);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);

        // Keyboard shortcuts reveal the activated tab.
        w->action(QStringLiteral("app:tab-1"))->trigger();
        QCOMPARE(w->activeTabIndex(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), 0), 5000);
        w->action(QStringLiteral("app:next-tab"))->trigger();
        QCOMPARE(w->activeTabIndex(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), 1), 5000);
        w->action(QStringLiteral("app:prev-tab"))->trigger();
        QCOMPARE(w->activeTabIndex(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), 0), 5000);
        w->action(QStringLiteral("app:tab-9"))->trigger();
        QCOMPARE(w->activeTabIndex(), 8);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), 8), 5000);

        // Clicking a tab and activating the far end both keep it on-screen.
        QTest::mouseClick(w->tabButton(0), Qt::LeftButton, Qt::NoModifier, QPoint(5, 5));
        QTRY_COMPARE_WITH_TIMEOUT(w->activeTabIndex(), 0, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), 0), 5000);
        w->activateTab(count - 1);
        QCOMPARE(w->activeTabIndex(), count - 1);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);

        // A title change that resizes the active tab keeps it fully visible.
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand(QStringLiteral("/title A very long restored session title that resizes the active tab")));
        QTRY_VERIFY_WITH_TIMEOUT(w->tabTitle(count - 1).startsWith(QStringLiteral("A very long restored")), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 1), 5000);

        // Closing the active tab activates and reveals its neighbor.
        QVERIFY(w->closeTab(count - 1));
        QCOMPARE(w->activeTabIndex(), count - 2);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), count - 2), 5000);
        QVERIFY(waitTabReady(w.data(), count - 2));

        // Ctrl+T creates and reveals a new tab at the end.
        const int before = w->tabCount();
        QVERIFY(w->newTab());
        QTRY_COMPARE_WITH_TIMEOUT(w->tabCount(), before + 1, 5000);
        QCOMPARE(w->activeTabIndex(), before);
        QTRY_VERIFY_WITH_TIMEOUT(tabButtonFullyVisible(w.data(), before), 5000);
        QVERIFY(waitTabReady(w.data(), before));
    }

    void closingTabClearsItsPersistedId() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QSettings().remove(QStringLiteral("tabs"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        const QString id0 = w->tabClient(0)->sessionId();
        QVERIFY(!id0.isEmpty());
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        const QString id1 = w->tabClient(1)->sessionId();
        QVERIFY(!id1.isEmpty() && id1 != id0);
        QTRY_VERIFY_WITH_TIMEOUT(QSettings().value(QStringLiteral("tabs/open")).toStringList().contains(id1), 5000);
        QVERIFY(w->closeTab(1));
        QTRY_COMPARE_WITH_TIMEOUT(QSettings().value(QStringLiteral("tabs/open")).toStringList(),
                                  QStringList{id0}, 5000);
        QVERIFY(!QSettings().value(QStringLiteral("tabs/open")).toStringList().contains(id1));
        QCOMPARE(QSettings().value(QStringLiteral("tabs/active")).toInt(), 0);
    }

    void unknownPersistedTabIsDropped() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint' "
                                    "FAKE_ACP_BAD_SESSIONS=S-missing"));
        QSettings s;
        s.remove(QStringLiteral("tabs"));
        s.setValue(QStringLiteral("tabs/open"), QStringList{QStringLiteral("S-missing"), QStringLiteral("S-keep")});
        s.setValue(QStringLiteral("tabs/cwds"), QStringList{QStringLiteral("/tmp"), QStringLiteral("/tmp")});
        s.setValue(QStringLiteral("tabs/titles"), QStringList{QStringLiteral("Gone"), QStringLiteral("Kept")});
        s.setValue(QStringLiteral("tabs/active"), 1);
        QScopedPointer<MainWindow> w(makeWindow());
        // Only the active saved tab is resumed at startup; the missing one is
        // a lazy placeholder until selected (and still persisted meanwhile).
        QTRY_VERIFY_WITH_TIMEOUT(w->tabCount() == 2 && w->activeTabIndex() == 1
                                 && waitTabReady(w.data(), 1), 15000);
        QCOMPARE(w->tabTitle(1), QStringLiteral("Kept"));
        QCOMPARE(w->tabTitle(0), QStringLiteral("Gone"));
        QVERIFY(w->tabRestoring(0));
        QCOMPARE(QSettings().value(QStringLiteral("tabs/open")).toStringList(),
                 (QStringList{QStringLiteral("S-missing"), QStringLiteral("S-keep")}));
        // Selecting the dead saved tab tries to resume it, fails, and drops it.
        w->activateTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(w->tabCount() == 1 && w->tabClient(0)->sessionId() == QLatin1String("S-keep")
                                 && waitTabReady(w.data(), 0), 15000);
        QCOMPARE(w->tabTitle(0), QStringLiteral("Kept"));
        QCOMPARE(w->activeTabIndex(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(QSettings().value(QStringLiteral("tabs/open")).toStringList(),
                                  QStringList{QStringLiteral("S-keep")}, 5000);
        QVERIFY(!QSettings().value(QStringLiteral("tabs/open")).toStringList().contains(QStringLiteral("S-missing")));
    }

    void emptyNewSessionTabIsNeverPersisted() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QSettings s;
        s.remove(QStringLiteral("tabs"));
        QScopedPointer<MainWindow> w(makeWindow());
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isConnected(), 15000);
        QCOMPARE(w->tabTitle(0), QStringLiteral("New session"));
        w->close();
        QVERIFY(QSettings().value(QStringLiteral("tabs/open")).toStringList().isEmpty());
        QCOMPARE(QSettings().value(QStringLiteral("tabs/active"), -1).toInt(), -1);

        // A blank/empty saved id is skipped, not turned into a session.
        QSettings().setValue(QStringLiteral("tabs/open"), QStringList{QString()});
        QSettings().setValue(QStringLiteral("tabs/active"), 0);
        QScopedPointer<MainWindow> w2(makeWindow());
        QTRY_VERIFY_WITH_TIMEOUT(w2->client()->isConnected(), 15000);
        QTest::qWait(300);
        QCOMPARE(w2->tabCount(), 1);
        QCOMPARE(w2->tabTitle(0), QStringLiteral("New session"));
        QVERIFY(w2->tabClient(0)->sessionId().isEmpty());
    }

    // #107: resuming from the rail/Recent Sessions keeps the title known from
    // session/list immediately (the tab and the rail's active card).
    void resumedSessionKeepsKnownTitle() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_SESSIONS=many "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->rail()->sessionCount() > 0, 10000);
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        const int before = w->tabCount();
        emit w->rail()->resumeRequested(QStringLiteral("S-h0"), QStringLiteral("/tmp"));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabCount(), before + 1, 5000);
        const int idx = w->activeTabIndex();
        // The known title is shown even before the resumed session is ready.
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(idx), QStringLiteral("Refactor the ACP transport"), 5000);
        QVERIFY(waitTabReady(w.data(), idx));
        QCOMPARE(w->tabClient(idx)->sessionId(), QStringLiteral("S-h0"));
        QCOMPARE(w->tabTitle(idx), QStringLiteral("Refactor the ACP transport"));
        auto *activeCard = w->rail()->findChild<QFrame *>(QStringLiteral("railActive"));
        QVERIFY(activeCard);
        QTRY_VERIFY_WITH_TIMEOUT(activeCard->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(activeCard->accessibleName().contains(QStringLiteral("Refactor the ACP transport")), 5000);
    }

    // #108: a background tab whose agent dies and reconnects must not claim
    // there is no model/provider just because session/resume has no catalogue.
    void backgroundReconnectKeepsProviderStatus() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        QCOMPARE(w->tabStatus(0), QStringLiteral("ok"));

        auto *proc = w->tabClient(0)->findChild<QProcess *>();
        QVERIFY2(proc, "background agent has no child process");
        proc->kill();
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("Reconnected — session restored")), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 10000);

        w->activateTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
        QVERIFY(!w->noProvider());
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->bannerTitle() != QStringLiteral("Hermes has no model yet")
                                 || !w->chat()->isBannerVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready"))
                                 && !w->stateText().contains(QStringLiteral("no model")), 5000);
        QVERIFY(w->tabStatus(0) != QStringLiteral("warn"));
    }

    // #110 + #197: typing a slash command with arguments in the composer keeps
    // the text in the composer and runs the chosen command; Esc closes the menu
    // and keeps the typed line.
    void typedSlashCommandWithArgsRunsFromComposer() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto *input = w->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setFocus();
        QTest::keyClick(input, Qt::Key_Slash);
        QCOMPARE(input->toPlainText(), QStringLiteral("/"));
        QVERIFY(w->palette()->isOpen());
        QVERIFY(w->palette()->composerMode());
        QTest::keyClicks(input, QStringLiteral("title Design review"));
        QCOMPARE(input->toPlainText(), QStringLiteral("/title Design review"));
        QVERIFY(w->palette()->visibleIds().contains(QStringLiteral("/title")));
        QVERIFY2(w->palette()->visibleIds().first().startsWith(QStringLiteral("run:/title Design review")),
                 qPrintable(w->palette()->visibleIds().join(QLatin1Char('|'))));

        QString seenPrefill;
        bool answered = false;
        QTimer::singleShot(80, this, [&]() {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 8000) {
                for (QWidget *top : QApplication::topLevelWidgets()) {
                    auto *host = qobject_cast<CommandHostDialog *>(top);
                    if (!host || !host->isVisible() || host->plan().name != QLatin1String("title")) continue;
                    seenPrefill = host->textArgument();
                    answered = true;
                    QTest::mouseClick(host->saveButton(), Qt::LeftButton);
                    return;
                }
                QTest::qWait(30);
            }
        });
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(answered, 10000);
        QCOMPARE(seenPrefill, QStringLiteral("Design review"));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Design review"), 8000);

        // Esc closes the suggestion menu and keeps the typed text in the
        // composer (the menu closes without stealing the composer's text).
        input->setFocus();
        QTest::keyClick(input, Qt::Key_Slash);
        QVERIFY(w->palette()->isOpen());
        QTest::keyClicks(input, QStringLiteral("title Another name"));
        QCOMPARE(input->toPlainText(), QStringLiteral("/title Another name"));
        QTest::keyClick(input, Qt::Key_Escape);
        QVERIFY(!w->palette()->isOpen());
        QCOMPARE(input->toPlainText(), QStringLiteral("/title Another name"));
    }

    void composerPathButtonOpensPickerAndInsertsAtCursor() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTemporaryDir ws;
        QVERIFY(ws.isValid());
        QFile f(ws.filePath(QStringLiteral("note.txt")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("hello\n");
        f.close();
        w->applyWorkspace(ws.path(), HostManager::active());

        auto *ch = w->chat();
        ch->setComposerText(QStringLiteral("open  please"));
        auto *input = ch->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        QTextCursor cur = input->textCursor();
        cur.setPosition(5);   // between "open " and the second space
        input->setTextCursor(cur);

        QToolButton *pathBtn = nullptr;
        for (auto *b : ch->findChildren<QToolButton *>())
            if (b->toolTip().contains(QStringLiteral("Insert file or folder path"))) pathBtn = b;
        QVERIFY(pathBtn);
        pathBtn->click();

        auto *picker = ch->findChild<FilePicker *>();
        QVERIFY(picker);
        QVERIFY(picker->isVisible());
        QListWidgetItem *row = nullptr;
        for (int i = 0; i < picker->listWidget()->count(); ++i) {
            if (picker->listWidget()->item(i)->text() == QStringLiteral("note.txt")) {
                row = picker->listWidget()->item(i);
                break;
            }
        }
        QVERIFY(row);
        picker->listWidget()->setCurrentItem(row);
        picker->onRunHighlighted();

        QCOMPARE(ch->composerText(), QStringLiteral("open ./note.txt please"));
        QVERIFY(!picker->isVisible());
        QVERIFY(input->hasFocus());
    }

    // #197: a message that starts with "/" is still the user's own text; the
    // composer keeps focus and typing continues there.
    void slashLedPlainTextContinuesInComposerAndSends() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto *input = w->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setFocus();
        QTest::keyClick(input, Qt::Key_Slash);
        QCOMPARE(input->toPlainText(), QStringLiteral("/"));
        QVERIFY(w->palette()->isOpen());
        QTest::keyClicks(input, QStringLiteral("home/rick/notes.txt is missing"));
        QCOMPARE(input->toPlainText(), QStringLiteral("/home/rick/notes.txt is missing"));
        QVERIFY(!w->palette()->isOpen());
        QVERIFY(!input->isReadOnly());
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(([&]() {
            for (const auto &o : logged(QStringLiteral("session/prompt"))) {
                for (const auto &b : o.value("params").toObject().value("prompt").toArray()) {
                    if (b.toObject().value("text").toString().contains(
                            QStringLiteral("/home/rick/notes.txt is missing")))
                        return true;
                }
            }
            return false;
        })(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 10000);

        // "/ " (slash then space) is plain text too.
        input->setFocus();
        input->clear();
        QTest::keyClick(input, Qt::Key_Slash);
        QTest::keyClick(input, Qt::Key_Space);
        QTest::keyClicks(input, QStringLiteral("hello there"));
        QCOMPARE(input->toPlainText(), QStringLiteral("/ hello there"));
        QVERIFY(!w->palette()->isOpen());
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(([&]() {
            for (const auto &o : logged(QStringLiteral("session/prompt"))) {
                for (const auto &b : o.value("params").toObject().value("prompt").toArray()) {
                    if (b.toObject().value("text").toString() == QStringLiteral("/ hello there"))
                        return true;
                }
            }
            return false;
        })(), 10000);
    }

    // #199: ACP image content blocks from agent messages and tool results are
    // rendered inline in the transcript.
    void acpImageContentBlocksRenderInline() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("showimage"));
        QTRY_VERIFY_WITH_TIMEOUT(([&]() {
            for (ChatBlock *b : w->chat()->blocks())
                if (b->kind() == ChatBlock::Agent && b->mediaCount() >= 1) return true;
            return false;
        })(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 10000);

        emit w->chat()->promptSubmitted(QStringLiteral("toolimage"));
        QTRY_VERIFY_WITH_TIMEOUT(([&]() {
            for (ChatBlock *b : w->chat()->blocks())
                if (b->kind() == ChatBlock::Tool && b->mediaCount() >= 1) return true;
            return false;
        })(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 10000);
    }

    // #111: a failed turn marks the tab's status dot and status bar as an error.
    void failedTurnMarksActiveTabError() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->runCommand(QStringLiteral("fail")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("error"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Error")), 5000);
        auto *dot = w->tabButton(0)->findChild<QWidget *>(QStringLiteral("statusDot"));
        QVERIFY(dot);
        QVERIFY2(dot->toolTip().contains(QStringLiteral("Error")), qPrintable(dot->toolTip()));
        QVERIFY(dot->accessibleName().contains(QStringLiteral("Error")));
        // A new turn clears the error state.
        QVERIFY(w->runCommand(QStringLiteral("hello world")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
    }

    void failedTurnMarksBackgroundTabError() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        QVERIFY(w->tabClient(0)->sendPrompt(QStringLiteral("fail")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("error"), 8000);
        QCOMPARE(w->tabStatus(1), QStringLiteral("ok"));
        QVERIFY(!w->stateText().startsWith(QStringLiteral("Error")));
        auto *dot0 = w->tabButton(0)->findChild<QWidget *>(QStringLiteral("statusDot"));
        QVERIFY(dot0);
        QVERIFY2(dot0->toolTip().contains(QStringLiteral("Error")), qPrintable(dot0->toolTip()));
        // Switching to the failed tab shows its error state until a new turn.
        w->activateTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Error")), 5000);
        QCOMPARE(w->tabStatus(0), QStringLiteral("error"));
        QVERIFY(w->runCommand(QStringLiteral("hello world")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
    }

    // #113: Ctrl+Shift+Tab arrives from X11 as Ctrl+Shift+Key_Tab (not the
    // synthetic Backtab key). Real key events must switch to the previous tab.
    void ctrlShiftTabSwitchesToPreviousTab() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(w->newTab());
        QVERIFY(waitTabReady(w.data(), 2));
        QCOMPARE(w->tabCount(), 3);
        w->activateTab(1);
        QCOMPARE(w->activeTabIndex(), 1);

        QAction *prev = w->action(QStringLiteral("app:prev-tab"));
        QVERIFY(prev);
        QCOMPARE(prev->shortcut(), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab));
        const QString displayed = prev->shortcut().toString(QKeySequence::NativeText);
        bool listed = false;
        for (const auto &entry : w->shortcutList())
            if (entry.first == QStringLiteral("Previous Tab") && entry.second == displayed) listed = true;
        QVERIFY2(listed, qPrintable(displayed));

        // Focus the composer and send the physical key event through Qt's
        // shortcut dispatch (not triggering the QAction directly).
        auto *input = w->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setFocus();
        QTest::qWait(50);
        QTest::keyClick(input, Qt::Key_Tab, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(w->activeTabIndex(), 0, 2000);
        // Wraps from the first tab to the last.
        QTest::keyClick(input, Qt::Key_Tab, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE_WITH_TIMEOUT(w->activeTabIndex(), 2, 2000);
        // Ctrl+Tab still moves forward.
        QTest::keyClick(input, Qt::Key_Tab, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(w->activeTabIndex(), 0, 2000);
    }

    // #114 (A): a background tab whose agent reconnects keeps its toolbar
    // model / reasoning / permission pickers, and changing one sends the
    // config update to that tab's client.
    void backgroundReconnectKeepsModelPickers() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        QCOMPARE(w->configCombo(QStringLiteral("reasoning_effort"))->currentData().toString(),
                 QStringLiteral("medium"));

        auto *proc = w->tabClient(0)->findChild<QProcess *>();
        QVERIFY2(proc, "background agent has no child process");
        proc->kill();
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("Reconnected — session restored")), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w->tabStatus(0) != QStringLiteral("warn"), 10000);

        w->activateTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("edit_approval_policy")) != nullptr, 5000);
        QVERIFY(!w->noProvider());

        QComboBox *combo = w->configCombo(QStringLiteral("reasoning_effort"));
        const int high = combo->findData(QStringLiteral("high"));
        QVERIFY(high >= 0);
        combo->setCurrentIndex(high);
        emit combo->activated(high);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort"))->currentData().toString(),
                                  QStringLiteral("high"), 5000);
        const QString sid = w->tabClient(0)->sessionId();
        QTRY_VERIFY_WITH_TIMEOUT(!logged(QStringLiteral("session/set_config_option")).isEmpty(), 5000);
        const QJsonObject p = logged(QStringLiteral("session/set_config_option")).last().value("params").toObject();
        QCOMPARE(p.value("sessionId").toString(), sid);
        QCOMPARE(p.value("configId").toString(), QStringLiteral("reasoning_effort"));
        QCOMPARE(p.value("value").toString(), QStringLiteral("high"));
    }

    // #114 (B): resuming a session from the rail keeps the toolbar pickers,
    // and changing one targets the resumed session's client.
    void resumedSessionKeepsModelPickers() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_SESSIONS=many "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        const int before = w->tabCount();
        emit w->rail()->resumeRequested(QStringLiteral("S-h1"), QStringLiteral("/tmp"));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabCount(), before + 1, 5000);
        const int idx = w->activeTabIndex();
        QVERIFY(waitTabReady(w.data(), idx));
        QCOMPARE(w->tabClient(idx)->sessionId(), QStringLiteral("S-h1"));

        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("edit_approval_policy")) != nullptr, 5000);
        QComboBox *combo = w->configCombo(QStringLiteral("model"));
        const int large = combo->findData(QStringLiteral("fake/large"));
        QVERIFY(large >= 0);
        combo->setCurrentIndex(large);
        emit combo->activated(large);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                  QStringLiteral("fake/large"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!logged(QStringLiteral("session/set_config_option")).isEmpty(), 5000);
        const QJsonObject p = logged(QStringLiteral("session/set_config_option")).last().value("params").toObject();
        QCOMPARE(p.value("sessionId").toString(), QStringLiteral("S-h1"));
        QCOMPARE(p.value("configId").toString(), QStringLiteral("model"));
        QCOMPARE(p.value("value").toString(), QStringLiteral("fake/large"));
    }

    // #117: a slash inside normal prose (e.g. an absolute path) is plain text
    // and the message sends intact; the palette only opens at the start.
    void midMessageSlashPathSendsIntact() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto *input = w->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setFocus();
        QTest::qWait(30);
        QTest::keyClicks(input, QStringLiteral("create "));
        QTest::keyClick(input, Qt::Key_Slash);
        QVERIFY(!w->palette()->isOpen());
        QTest::keyClicks(input, QStringLiteral("home/rick/qa_perm_ok.txt"));
        QCOMPARE(input->toPlainText(), QStringLiteral("create /home/rick/qa_perm_ok.txt"));
        QVERIFY(!w->palette()->isOpen());
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(([&]() {
            for (const auto &o : logged(QStringLiteral("session/prompt"))) {
                for (const auto &b : o.value("params").toObject().value("prompt").toArray()) {
                    if (b.toObject().value("text").toString().contains(
                            QStringLiteral("create /home/rick/qa_perm_ok.txt")))
                        return true;
                }
            }
            return false;
        })(), 10000);
    }

    // #116: /approvals is seeded from Hermes's approval mode, offers the
    // Manual/Smart/Off choices, and applies the chosen value.
    void approvalsDialogAppliesMode() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("approvals")));
        auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isBusy(), 10000);
        QCOMPARE(host->pickerCount(), 3);
        QCOMPARE(host->currentPickerValue(), QStringLiteral("smart"));
        QStringList modes;
        for (int i = 0; i < host->pickerList()->count(); ++i) {
            const QString v = host->pickerList()->item(i)->data(Qt::UserRole).toString();
            if (!v.isEmpty()) modes << v;
        }
        modes.sort();
        QCOMPARE(modes, (QStringList{"manual", "off", "smart"}));
        host->setSelectedValue(QStringLiteral("off"));
        QVERIFY(host->saveButton()->isEnabled());
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 10000);
        bool sentOff = false;
        for (const auto &o : logged(QStringLiteral("session/prompt"))) {
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                if (b.toObject().value("text").toString() == QStringLiteral("/approvals off"))
                    sentOff = true;
        }
        QVERIFY2(sentOff, "Save did not send /approvals off");
    }

    // #118: Esc dismisses a modal CommandHost dialog and leaves no modal state
    // behind (Ctrl+T works again right after).
    void escapeDismissesCommandHostAndRestoresShortcuts() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        bool sawDialog = false;
        QTimer::singleShot(50, this, [&]() {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 8000) {
                for (QWidget *top : QApplication::topLevelWidgets()) {
                    auto *host = qobject_cast<CommandHostDialog *>(top);
                    if (!host || !host->isVisible() || host->plan().name != QLatin1String("approvals")) continue;
                    sawDialog = true;
                    QTest::keyClick(host, Qt::Key_Escape);
                    return;
                }
                QTest::qWait(30);
            }
        });
        w->triggerCommand(QStringLiteral("approvals"));
        QVERIFY(sawDialog);
        QTRY_VERIFY_WITH_TIMEOUT(QApplication::activeModalWidget() == nullptr, 2000);
        const int before = w->tabCount();
        auto *input = w->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        w->activateWindow();
        QApplication::setActiveWindow(w.data());
        QTest::qWait(50);
        input->setFocus();
        QTest::keyClick(input, Qt::Key_T, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabCount(), before + 1, 3000);
    }

    // #122: Keyboard Shortcuts lists the Files Panel shortcut.
    void shortcutListIncludesFilesPanel() {
        QScopedPointer<MainWindow> w(makeWindow());
        const QString expected = QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E).toString(QKeySequence::NativeText);
        bool found = false;
        for (const auto &entry : w->shortcutList()) {
            if (entry.first == QStringLiteral("Files Panel") && entry.second == expected) found = true;
        }
        QVERIFY2(found, qPrintable(expected));
    }

    // #123: the toolbar Commands button keeps its label and tooltip across a
    // theme switch/restyle.
    void toolbarCommandsLabelStableAcrossTheme() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto *btn = qobject_cast<QToolButton *>(w->toolbar()->widgetForAction(w->action(QStringLiteral("app:palette"))));
        QVERIFY(btn);
        QCOMPARE(btn->text(), QStringLiteral("Commands"));
        const QString tip = btn->toolTip();
        QVERIFY(!tip.isEmpty());
        const Theme::Mode old = Theme::instance().mode();
        Theme::instance().setMode(Theme::Mode::Light);
        QTRY_COMPARE_WITH_TIMEOUT(btn->text(), QStringLiteral("Commands"), 2000);
        QCOMPARE(btn->toolTip(), tip);
        Theme::instance().setMode(Theme::Mode::Dark);
        QTRY_COMPARE_WITH_TIMEOUT(btn->text(), QStringLiteral("Commands"), 2000);
        QCOMPARE(btn->toolTip(), tip);
        Theme::instance().setMode(old);
    }

    // #124: at the minimum window size and 120% zoom every welcome action card
    // stays reachable inside the scrollable empty state.
    void welcomeCardsReachableAtMinSizeAndZoom() {
        const double oldScale = Theme::instance().scale();
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->findChild<QPushButton *>(QStringLiteral("emptyAction")) != nullptr, 3000);
        Theme::instance().setScale(1.2);
        w->resize(720, 480);
        QTest::qWait(150);
        auto *scroll = w->chat()->findChild<QScrollArea *>(QStringLiteral("emptyStateScroll"));
        QVERIFY2(scroll, "welcome area is not scrollable");
        QVERIFY(scroll->widget());
        QVERIFY(scroll->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff);
        const QList<QPushButton *> cards = w->chat()->findChildren<QPushButton *>(QStringLiteral("emptyAction"));
        QVERIFY(!cards.isEmpty());
        for (QPushButton *card : cards) {
            QVERIFY(card->isVisible());
            scroll->ensureWidgetVisible(card);
            QCoreApplication::processEvents();
            const QRect inViewport(card->mapTo(scroll->viewport(), QPoint(0, 0)), card->size());
            QVERIFY2(scroll->viewport()->rect().intersects(inViewport),
                     qPrintable(card->accessibleName() + QStringLiteral(" is clipped")));
        }
        Theme::instance().setScale(oldScale);
    }

    // #125: an irregular Hermes reasoning label ("Xhigh") displays as "XHigh"
    // while the combo still carries the raw value "xhigh".
    void reasoningPickerNormalisesXHighCasing() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_REASONING_XHIGH=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("reasoning_effort")) != nullptr, 5000);
        QComboBox *combo = w->configCombo(QStringLiteral("reasoning_effort"));
        const int xh = combo->findData(QStringLiteral("xhigh"));
        QVERIFY(xh >= 0);
        QCOMPARE(combo->itemText(xh), QStringLiteral("XHigh"));
        QCOMPARE(combo->itemData(xh).toString(), QStringLiteral("xhigh"));
    }

    // #134: steering while idle must not send a hidden prompt (or start a new
    // session); the dialog resolves promptly and explains there is no turn.
    void steerWhileIdleExplainsAndSendsNothing() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        const int sessionsBefore = logged(QStringLiteral("session/new")).size();
        QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("steer")));
        auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        host->setTextArgument(QStringLiteral("use the other branch"));
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 3000);
        QCOMPARE(host->result(), int(QDialog::Accepted));
        QVERIFY2(chatText(w.data()).contains(QStringLiteral("No active turn to steer")),
                 qPrintable(chatText(w.data())));
        for (const auto &o : logged(QStringLiteral("session/prompt"))) {
            for (const auto &b : o.value("params").toObject().value("prompt").toArray()) {
                const QString text = b.toObject().value("text").toString();
                QVERIFY2(!text.startsWith(QStringLiteral("/steer")), qPrintable(text));
            }
        }
        QCOMPARE(logged(QStringLiteral("session/new")).size(), sessionsBefore);
    }

    // #134: while a turn is running, /steer is dispatched immediately (not
    // queued behind the turn where Hermes would treat it as idle).
    void steerWhileBusyReachesActiveTurn() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("slow"));
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isBusy(), 5000);
        QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("steer")));
        auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        host->setTextArgument(QStringLiteral("avoid deleting the cache"));
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 5000);
        QCOMPARE(host->result(), int(QDialog::Accepted));
        bool sentSteer = false;
        for (const auto &o : logged(QStringLiteral("session/prompt")))
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                if (b.toObject().value("text").toString() == QStringLiteral("/steer avoid deleting the cache"))
                    sentSteer = true;
        QVERIFY2(sentSteer, "busy steer did not reach the active turn");
        w->client()->cancelTurn();
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
    }

    // #148: the compress preview area is shown in full inside the dialog (not
    // clipped under the footer) at normal and high interface scale.
    void compressPreviewIsNotClipped() {
        const double oldScale = Theme::instance().scale();
        const Theme::Mode oldMode = Theme::instance().mode();
        Theme::instance().setMode(Theme::Mode::Dark);
        const QStringList report = {
            QStringLiteral("Preview — no changes made"),
            QStringLiteral("Would compress 12 of 20 message(s) (48% of the context) into 4 summary message(s)."),
            QStringLiteral("Estimated tokens: 18,432 → 6,120 (saved 12,312)."),
            QStringLiteral("Remaining after compression: 8 messages kept verbatim."),
            QStringLiteral("Older turns are summarized; recent turns and the current goal stay intact."),
        };
        const QString text = report.join(QLatin1Char('\n'));
        for (double scale : {1.0, 1.49}) {
            Theme::instance().setScale(scale);
            CommandCatalog::Command cmd;
            cmd.name = QStringLiteral("compress");
            cmd.label = QStringLiteral("Compress context");
            CommandHostDialog d(CommandUi::planFor(QStringLiteral("compress")), cmd);
            d.show();
            QTest::qWait(80);
            const int before = d.height();
            d.setBodyText(text);
            QCoreApplication::processEvents();
            QTest::qWait(80);
            auto *edit = d.findChild<QTextEdit *>(QStringLiteral("commandInfoBodyText"));
            QVERIFY(edit);
            QVERIFY(edit->isVisible());
            QVERIFY2(d.height() > before,
                     qPrintable(QStringLiteral("preview dialog did not grow at scale %1: %2")
                                    .arg(scale).arg(d.height())));
            QVERIFY2(edit->height() >= edit->minimumHeight(),
                     qPrintable(QStringLiteral("preview clipped at scale %1: %2 < %3")
                                    .arg(scale).arg(edit->height()).arg(edit->minimumHeight())));
            // The preview's bottom edge sits above the dialog buttons (footer).
            const QPoint editBottom = edit->mapTo(&d, QPoint(0, edit->height()));
            QWidget *save = d.saveButton();
            QVERIFY(save);
            const QPoint btnTop = save->mapTo(&d, QPoint(0, 0));
            QVERIFY2(editBottom.y() <= btnTop.y(),
                     qPrintable(QStringLiteral("preview overlaps footer at scale %1: edit bottom %2, buttons top %3")
                                    .arg(scale).arg(editBottom.y()).arg(btnTop.y())));
            QVERIFY(edit->viewport()->height() >= edit->fontMetrics().lineSpacing() * 3);
            // Full text is in the widget and either visible or scrollable.
            QCOMPARE(edit->toPlainText(), text);
            if (edit->viewport()->height() < edit->document()->size().height()) {
                QVERIFY(edit->verticalScrollBarPolicy() != Qt::ScrollBarAlwaysOff);
                QVERIFY(edit->verticalScrollBar()->maximum() > 0);
            }
            d.reject();
        }
        Theme::instance().setScale(oldScale);
        Theme::instance().setMode(oldMode);
    }

    // #139: Restart Agent uses the latest saved executable override; a bogus
    // override surfaces a clear error instead of falling back to the old path.
    void restartAgentUsesSavedExecutableOverrideAndReportsBadPath() {
        const QString savedOverride = QSettings().value("hermes/executable").toString();
        struct RestoreOverride {
            QString saved;
            ~RestoreOverride() {
                if (saved.isEmpty()) QSettings().remove("hermes/executable");
                else QSettings().setValue("hermes/executable", saved);
            }
        } restore{savedOverride};

        writeWrapper();
        const QString pathA = m_wrapper;
        const QString pathB = m_dir.filePath("alt-hermes");
        QFile alt(pathB);
        QVERIFY(alt.open(QIODevice::WriteOnly | QIODevice::Truncate));
        alt.write(QStringLiteral("#!/bin/sh\nexport FAKE_ACP_VERSION=9.0.0 FAKE_ACP_LOG='%1'\n"
                                 "exec python3 '%2' \"$@\"\n")
                      .arg(m_log, QStringLiteral(FAKE_ACP_SCRIPT)).toUtf8());
        alt.close();
        alt.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

        QSettings().setValue("hermes/executable", pathA);
        MainWindow::Options o;
        o.centerOnScreen = false;
        QScopedPointer<MainWindow> w(new MainWindow(o));
        w->resize(1280, 820);
        w->show();
        QVERIFY(waitDiscovered(w.data()));
        QCOMPARE(w->client()->resolvedExecutable(), pathA);
        QCOMPARE(w->client()->agentVersion(), QStringLiteral("0.23.3"));

        // Change the override in Settings storage, then Restart Agent.
        QSettings().setValue("hermes/executable", pathB);
        QSignalSpy restored(w->client(), &AcpClient::sessionRestored);
        w->action(QStringLiteral("app:restart"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(restored.count(), 1, 15000);
        QCOMPARE(w->client()->resolvedExecutable(), pathB);
        QCOMPARE(w->client()->agentVersion(), QStringLiteral("9.0.0"));

        // Bogus override: clear error, no fallback to the previous executable.
        const QString bogus = m_dir.filePath("missing/hermes-bogus");
        QSettings().setValue("hermes/executable", bogus);
        QSignalSpy errors(w->client(), &AcpClient::errorOccurred);
        w->action(QStringLiteral("app:restart"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(errors.count() >= 1, 5000);
        QVERIFY2(errors.first().at(0).toString().contains(bogus),
                 qPrintable(errors.first().at(0).toString()));
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText() == QStringLiteral("Not connected"), 5000);
        bool bannerShowsPath = false;
        if (auto *banner = w->chat()->findChild<QFrame *>(QStringLiteral("banner"))) {
            for (QLabel *l : banner->findChildren<QLabel *>())
                if (l->text().contains(bogus) && l->text().contains(QStringLiteral("can't be used")))
                    bannerShowsPath = true;
        }
        QVERIFY2(bannerShowsPath, "invalid override error not surfaced in the banner");
        QCOMPARE(w->client()->resolvedExecutable(), bogus);

        // Fix the override and retry: recovers and restores the session.
        QSettings().setValue("hermes/executable", pathB);
        QSignalSpy recovered(w->client(), &AcpClient::sessionRestored);
        w->action(QStringLiteral("app:restart"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(recovered.count(), 1, 15000);
        QCOMPARE(w->client()->resolvedExecutable(), pathB);
        QVERIFY(w->client()->isReady());
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
    }

    // #149: the Settings Hermes Agent card updates in place when Restart Agent
    // fails with a bogus override (no stale green Connected until reopen).
    void settingsAgentStatusReflectsFailedRestart() {
        const QString savedOverride = QSettings().value("hermes/executable").toString();
        struct RestoreOverride {
            QString saved;
            ~RestoreOverride() {
                if (saved.isEmpty()) QSettings().remove("hermes/executable");
                else QSettings().setValue("hermes/executable", saved);
            }
        } restore{savedOverride};

        writeWrapper();
        const QString bogus = m_dir.filePath("missing/hermes-bogus");
        QSettings().setValue("hermes/executable", m_wrapper);
        MainWindow::Options o;
        o.centerOnScreen = false;
        QScopedPointer<MainWindow> w(new MainWindow(o));
        w->resize(1280, 820);
        w->show();
        QVERIFY(waitDiscovered(w.data()));
        SettingsDialog *dlg = w->openSettings(QStringLiteral("agent"));
        QVERIFY(dlg);
        QTRY_VERIFY_WITH_TIMEOUT(dlg->isVisible(), 3000);
        auto *status = dlg->findChild<QLabel *>(QStringLiteral("settingsAgentStatus"));
        auto *detail = dlg->findChild<QLabel *>(QStringLiteral("settingsAgentDetail"));
        auto *restart = dlg->findChild<QPushButton *>(QStringLiteral("settingsRestartAgent"));
        QVERIFY(status);
        QVERIFY(detail);
        QVERIFY(restart);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Connected to")), 5000);

        QLineEdit *override = nullptr;
        for (auto *e : dlg->findChildren<QLineEdit *>())
            if (e->accessibleName() == QStringLiteral("Hermes executable override")) override = e;
        QVERIFY(override);
        override->setText(bogus);
        emit override->editingFinished();
        QVERIFY(dlg->saveChanges());
        QTest::mouseClick(restart, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(status->text(), QStringLiteral("Not connected"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(detail->text().contains(bogus), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText() == QStringLiteral("Not connected"), 5000);
        // The dialog stays open and reflects the failure without reopening.
        QVERIFY(dlg->isVisible());
        dlg->close();
    }

    // #140: session/resume replay on Restart Agent rebuilds the transcript
    // without duplicating the assistant messages already shown.
    void reconnectReplayDoesNotDuplicateTranscript() {
        const QString replay = m_dir.filePath("replay-active.jsonl");
        QFile::remove(replay);
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint' "
                                    "FAKE_ACP_REPLAY_FILE='%1'").arg(replay));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Hello, world!")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
        emit w->chat()->promptSubmitted(QStringLiteral("second message"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("echo:second message@")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
        QCOMPARE(countOf(chatText(w.data()), QStringLiteral("Hello, world!")), 1);
        QCOMPARE(countOf(chatText(w.data()), QStringLiteral("echo:second message@")), 1);
        w->chat()->setComposerText(QStringLiteral("draft survives replay"));

        w->action(QStringLiteral("app:restart"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Reconnected — session restored")), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady() && !w->client()->isBusy(), 5000);
        QString after = chatText(w.data());
        QCOMPARE(countOf(after, QStringLiteral("Hello, world!")), 1);
        QCOMPARE(countOf(after, QStringLiteral("echo:second message@")), 1);
        QVERIFY(after.contains(QStringLiteral("second message")));
        QCOMPARE(w->chat()->composerText(), QStringLiteral("draft survives replay"));

        // A second restart still leaves one copy of each message.
        w->action(QStringLiteral("app:restart"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(countOf(chatText(w.data()), QStringLiteral("Reconnected — session restored")) >= 1
                                 && !w->client()->isBusy(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
        after = chatText(w.data());
        QCOMPARE(countOf(after, QStringLiteral("Hello, world!")), 1);
        QCOMPARE(countOf(after, QStringLiteral("echo:second message@")), 1);
    }

    // #140 (background tab): reconnect replay in a hidden tab is deduped there
    // too, without touching the active tab's transcript.
    void backgroundReconnectReplayDoesNotDuplicateTranscript() {
        const QString replay = m_dir.filePath("replay-background.jsonl");
        QFile::remove(replay);
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint' "
                                    "FAKE_ACP_REPLAY_FILE='%1'").arg(replay));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Hello, world!")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
        const QString tabZeroBefore = tabChatText(w.data(), 0);
        QCOMPARE(countOf(tabZeroBefore, QStringLiteral("Hello, world!")), 1);

        QVERIFY(w->newTab());
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        const QString tabOneBefore = tabChatText(w.data(), 1);

        auto *proc = w->tabClient(0)->findChild<QProcess *>();
        QVERIFY2(proc, "background agent has no child process");
        proc->kill();
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("Reconnected — session restored")), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w->tabClient(0)->isReady(), 10000);
        const QString after = tabChatText(w.data(), 0);
        QCOMPARE(countOf(after, QStringLiteral("Hello, world!")), 1);
        QCOMPARE(tabChatText(w.data(), 1), tabOneBefore);
    }

    // #152: relaunching with saved tabs restores the replayed multi-turn
    // conversation with separate user bubbles and assistant replies — no
    // dropped user turns and no replies concatenated across turns. Covers the
    // active restored tab and a background restored tab.
    void restoredTabsRebuildSeparateUserAndAssistantTurns() {
        const QString replay = m_dir.filePath("replay-restore-152.jsonl");
        QFile::remove(replay);
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint' "
                                    "FAKE_ACP_REPLAY_FILE='%1'").arg(replay));
        QSettings().remove(QStringLiteral("tabs"));
        const QString r1 = QStringLiteral("echo:alpha one@0.23.3");
        const QString r2 = QStringLiteral("echo:alpha two@0.23.3");
        const QString r3 = QStringLiteral("echo:alpha three@0.23.3");
        const QString b1 = QStringLiteral("echo:beta one@0.23.3");
        const QString b2 = QStringLiteral("echo:beta two@0.23.3");
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QVERIFY(waitDiscovered(w.data()));
            emit w->chat()->promptSubmitted(QStringLiteral("alpha one"));
            QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(r1), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
            emit w->chat()->promptSubmitted(QStringLiteral("alpha two"));
            QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(r2), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
            emit w->chat()->promptSubmitted(QStringLiteral("alpha three"));
            QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(r3), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);

            QVERIFY(w->newTab());
            QVERIFY(waitTabReady(w.data(), 1));
            emit w->tabChat(1)->promptSubmitted(QStringLiteral("beta one"));
            QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(b1), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->tabClient(1)->isBusy(), 5000);
            emit w->tabChat(1)->promptSubmitted(QStringLiteral("beta two"));
            QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(b2), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->tabClient(1)->isBusy(), 5000);
            w->activateTab(0);
            w->close();
        }

        auto blocksOf = [](ChatPane *ch) {
            QStringList out;
            for (auto *b : ch->findChildren<ChatBlock *>())
                out << (b->kind() == ChatBlock::User ? QStringLiteral("user:") : QStringLiteral("other:"))
                           + b->plainText();
            return out;
        };
        QScopedPointer<MainWindow> w2(makeWindow());
        QTRY_COMPARE_WITH_TIMEOUT(w2->tabCount(), 2, 15000);
        // Active restored tab resumes at startup; the background one restores
        // its transcript when first selected.
        QTRY_VERIFY_WITH_TIMEOUT(w2->tabClient(0) && w2->tabClient(0)->isReady(), 15000);
        QVERIFY(w2->tabRestoring(1));
        QVERIFY(!w2->tabClient(1)->isReady());
        QTRY_COMPARE_WITH_TIMEOUT(blocksOf(w2->tabChat(0)).size(), 6, 10000);

        const QStringList tab0 = blocksOf(w2->tabChat(0));
        const QStringList want0 = {
            QStringLiteral("user:alpha one"),
            QStringLiteral("other:") + r1,
            QStringLiteral("user:alpha two"),
            QStringLiteral("other:") + r2,
            QStringLiteral("user:alpha three"),
            QStringLiteral("other:") + r3,
        };
        QCOMPARE(tab0, want0);
        QVERIFY(!tab0.at(1).contains(QStringLiteral("alpha two")));
        QVERIFY(!tab0.at(1).contains(r2));
        QVERIFY(!tab0.at(3).contains(r3));

        w2->activateTab(1);
        QTRY_VERIFY_WITH_TIMEOUT(w2->tabClient(1) && w2->tabClient(1)->isReady(), 15000);
        // Wait until the replayed transcript has the full conversation.
        QTRY_COMPARE_WITH_TIMEOUT(blocksOf(w2->tabChat(1)).size(), 4, 10000);
        const QStringList tab1 = blocksOf(w2->tabChat(1));
        const QStringList want1 = {
            QStringLiteral("user:beta one"),
            QStringLiteral("other:") + b1,
            QStringLiteral("user:beta two"),
            QStringLiteral("other:") + b2,
        };
        QCOMPARE(tab1, want1);
        QVERIFY(!tab1.at(1).contains(b2));
    }

    // #154: session restore after #152 must also preserve Thoughts blocks and
    // tool cards (completed and failed), grouped in turn order alongside the
    // separate user/assistant bubbles, across active and background tabs.
    void restoredTabsKeepThoughtsAndToolCards() {
        const QString replay = m_dir.filePath("replay-restore-154.jsonl");
        QFile::remove(replay);
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint' "
                                    "FAKE_ACP_REPLAY_FILE='%1'").arg(replay));
        QSettings().remove(QStringLiteral("tabs"));
        const QString p1 = QStringLiteral("think alpha one");
        const QString p2 = QStringLiteral("think alpha two");
        const QString p3 = QStringLiteral("think alpha three");
        const QString r1 = QStringLiteral("echo:think alpha one@0.23.3");
        const QString r2 = QStringLiteral("echo:think alpha two@0.23.3");
        const QString r3 = QStringLiteral("echo:think alpha three@0.23.3");
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QVERIFY(waitDiscovered(w.data()));
            for (const auto &pair : {qMakePair(p1, r1), qMakePair(p2, r2), qMakePair(p3, r3)}) {
                emit w->chat()->promptSubmitted(pair.first);
                QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(pair.second), 10000);
                QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
            }

            QVERIFY(w->newTab());
            QVERIFY(waitTabReady(w.data(), 1));
            emit w->tabChat(1)->promptSubmitted(QStringLiteral("demo"));
            QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(QStringLiteral("The client lives in")), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->tabClient(1)->isBusy(), 5000);
            emit w->tabChat(1)->promptSubmitted(QStringLiteral("toolfail"));
            QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 1).contains(QStringLiteral("The read failed: no such file.")), 10000);
            QTRY_VERIFY_WITH_TIMEOUT(!w->tabClient(1)->isBusy(), 5000);
            w->activateTab(0);
            w->close();
        }

        auto blocksOf = [](ChatPane *ch) {
            QStringList out;
            for (auto *b : ch->findChildren<ChatBlock *>()) {
                switch (b->kind()) {
                    case ChatBlock::User: out << QStringLiteral("user:") + b->plainText(); break;
                    case ChatBlock::Agent: out << QStringLiteral("agent:") + b->plainText(); break;
                    case ChatBlock::Thinking: out << QStringLiteral("think:") + b->plainText(); break;
                    case ChatBlock::Tool:
                        out << QStringLiteral("tool:") + b->plainText() + QStringLiteral("|")
                                   + b->toolStatus() + QStringLiteral("|") + b->toolOutput();
                        break;
                    case ChatBlock::Notice: break;  // reconnect/system notes are not replay content
                }
            }
            return out;
        };
        auto allThinkingHaveToggle = [](ChatPane *ch) {
            for (auto *b : ch->findChildren<ChatBlock *>()) {
                if (b->kind() != ChatBlock::Thinking) continue;
                bool found = false;
                for (auto *btn : b->findChildren<QToolButton *>())
                    if (btn->objectName() == QStringLiteral("blockToggle")
                        && btn->text() == QStringLiteral("Thoughts"))
                        found = true;
                if (!found) return false;
            }
            return true;
        };

        QScopedPointer<MainWindow> w2(makeWindow());
        QTRY_COMPARE_WITH_TIMEOUT(w2->tabCount(), 2, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w2->tabClient(0) && w2->tabClient(0)->isReady(), 15000);
        QVERIFY(w2->tabRestoring(1));
        QVERIFY(!w2->tabClient(1)->isReady());
        QTRY_COMPARE_WITH_TIMEOUT(blocksOf(w2->tabChat(0)).size(), 9, 10000);

        const QStringList want0 = {
            QStringLiteral("user:") + p1,
            QStringLiteral("think:Thinking about alpha one."),
            QStringLiteral("agent:") + r1,
            QStringLiteral("user:") + p2,
            QStringLiteral("think:Thinking about alpha two."),
            QStringLiteral("agent:") + r2,
            QStringLiteral("user:") + p3,
            QStringLiteral("think:Thinking about alpha three."),
            QStringLiteral("agent:") + r3,
        };
        QCOMPARE(blocksOf(w2->tabChat(0)), want0);
        QVERIFY(allThinkingHaveToggle(w2->tabChat(0)));

        w2->activateTab(1);
        QTRY_VERIFY_WITH_TIMEOUT(w2->tabClient(1) && w2->tabClient(1)->isReady(), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(blocksOf(w2->tabChat(1)).size(), 9, 10000);
        const QStringList tab1 = blocksOf(w2->tabChat(1));
        QVERIFY(tab1.size() == 9);
        QCOMPARE(tab1.at(0), QStringLiteral("user:demo"));
        QCOMPARE(tab1.at(1), QStringLiteral("think:I should look at the repository layout first, then summarise the build steps."));
        QCOMPARE(tab1.at(2), QStringLiteral("tool:ls -la src/|completed|acpclient.cpp\nchatpane.cpp\n"
                                            "commandcatalog.cpp\nmainwindow.cpp\ntheme.cpp"));
        QCOMPARE(tab1.at(3), QStringLiteral("think:The listing confirms the main files. I'll explain how to build and run the tests."));
        QVERIFY(tab1.at(4).startsWith(QStringLiteral("agent:The client lives in")));
        QCOMPARE(tab1.at(5), QStringLiteral("user:toolfail"));
        QCOMPARE(tab1.at(6), QStringLiteral("think:I should inspect /nonexistent before answering."));
        QCOMPARE(tab1.at(7), QStringLiteral("tool:cat /nonexistent|failed|"
                                            "cat: /nonexistent: No such file or directory"));
        QCOMPARE(tab1.at(8), QStringLiteral("agent:The read failed: no such file."));
        QVERIFY(allThinkingHaveToggle(w2->tabChat(1)));

        // Reconnect replay on the restored tool tab must not duplicate any
        // thought, tool card, or reply (#140).
        w2->activateTab(1);
        QVERIFY(waitTabReady(w2.data(), 1));
        const QStringList beforeRestart = blocksOf(w2->tabChat(1));
        w2->action(QStringLiteral("app:restart"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w2.data(), 1).contains(QStringLiteral("Reconnected — session restored")), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w2->tabClient(1)->isReady() && !w2->tabClient(1)->isBusy(), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(blocksOf(w2->tabChat(1)), beforeRestart, 10000);
    }

    // #135: /undo removes the undone exchange from the visible transcript and
    // a following /retry matches the server state; cancel changes nothing.
    void undoUpdatesTranscriptAndRetryMatchesServer() {
        writeWrapper(QStringLiteral("FAKE_ACP_HAS_HISTORY=1"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Hello, world!")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
        emit w->chat()->promptSubmitted(QStringLiteral("second message"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("echo:second message@")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
        QVERIFY(chatText(w.data()).contains(QStringLiteral("echo:second message@")));

        // Cancelling the dialog leaves the transcript untouched.
        const QString beforeCancel = chatText(w.data());
        {
            QScopedPointer<QDialog> d(w->createCommandDialog(QStringLiteral("undo")));
            auto *h = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(h);
            h->show();
            w->wireCommandDialog(h);
            QTest::keyClick(h, Qt::Key_Escape);
            QTRY_VERIFY(!h->isVisible());
        }
        QCOMPARE(chatText(w.data()), beforeCancel);

        // Applying /undo drops the last exchange from the transcript.
        {
            QScopedPointer<QDialog> d(w->createCommandDialog(QStringLiteral("undo")));
            auto *h = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(h);
            h->show();
            w->wireCommandDialog(h);
            QTest::mouseClick(h->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!h->isVisible(), 10000);
            QCOMPARE(h->result(), int(QDialog::Accepted));
        }
        QTRY_VERIFY_WITH_TIMEOUT(!chatText(w.data()).contains(QStringLiteral("second message")), 3000);
        QVERIFY(chatText(w.data()).contains(QStringLiteral("Hello, world!")));

        // Retry now acts on the remaining exchange and appends its new reply.
        {
            QScopedPointer<QDialog> d(w->createCommandDialog(QStringLiteral("retry")));
            auto *h = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(h);
            h->show();
            w->wireCommandDialog(h);
            QTest::mouseClick(h->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!h->isVisible(), 10000);
            QCOMPARE(h->result(), int(QDialog::Accepted));
        }
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Hello again!")), 3000);
        QVERIFY(chatText(w.data()).contains(QStringLiteral("Hello, world!")));

        // A normal prompt after undo/retry still works.
        emit w->chat()->promptSubmitted(QStringLiteral("after undo"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("echo:after undo@")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
    }

    // #136: Retry Last Message visibly adds the retried reply while keeping the
    // original exchange in the thread.
    void retryAddsVisibleExchangeToTranscript() {
        writeWrapper(QStringLiteral("FAKE_ACP_HAS_HISTORY=1"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Hello, world!")), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy(), 5000);
        QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("retry")));
        auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 10000);
        QCOMPARE(host->result(), int(QDialog::Accepted));
        const QString text = chatText(w.data());
        QVERIFY2(text.contains(QStringLiteral("Hello, world!")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("Hello again!")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("Retried the last message.")), qPrintable(text));
        QVERIFY(!w->client()->isBusy());
    }

    // #137: applying /compress shows the quiet result in the transcript;
    // preview-only still stays in the dialog, unchanged.
    void compressApplySurfacesResult() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        {
            QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("compress")));
            auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
            QVERIFY(host);
            host->show();
            w->wireCommandDialog(host);
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 10000);
            QCOMPARE(host->result(), int(QDialog::Accepted));
        }
        QTRY_VERIFY_WITH_TIMEOUT(chatText(w.data()).contains(QStringLiteral("Context compressed")), 3000);
        {
            QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("compress")));
            auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
            QVERIFY(host);
            host->setCompressPreviewOnly(true);
            host->show();
            w->wireCommandDialog(host);
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(host->bodyText().contains(QStringLiteral("Compression preview")), 10000);
            QVERIFY(host->isVisible());
            QVERIFY(!host->isApplying());
            host->reject();
        }
    }

    // #116: saving /approvals from a not-yet-started new session starts the
    // session and applies the mode instead of failing inline.
    void approvalsSavesFromNewSession() {
        QScopedPointer<MainWindow> w(makeWindow());
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isConnected() && !w->client()->isReady(), 10000);
        QScopedPointer<QDialog> dlg(w->createCommandDialog(QStringLiteral("approvals")));
        auto *host = qobject_cast<CommandHostDialog *>(dlg.data());
        QVERIFY(host);
        host->show();
        w->wireCommandDialog(host);
        QCOMPARE(host->pickerCount(), 3);
        host->setSelectedValue(QStringLiteral("off"));
        QVERIFY(host->saveButton()->isEnabled());
        QTest::mouseClick(host->saveButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!host->isVisible(), 10000);
        QCOMPARE(host->result(), int(QDialog::Accepted));
        QVERIFY(host->errorText().isEmpty());
        bool sentOff = false;
        for (const auto &o : logged(QStringLiteral("session/prompt")))
            for (const auto &b : o.value("params").toObject().value("prompt").toArray())
                if (b.toObject().value("text").toString() == QStringLiteral("/approvals off"))
                    sentOff = true;
        QVERIFY2(sentOff, "Save from a new session did not apply /approvals off");
    }

    // #126: the toolbar model picker keeps the full model+provider text in
    // tooltip/accessible name and is wide enough to be readable.
    void modelPickerKeepsFullIdentityReadable() {
        const QString label = QStringLiteral("Custom endpoint · Qwen4-35B-A3B-ablate2way-extended");
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_MODEL_LABEL='%1' "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'").arg(label));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QComboBox *combo = w->configCombo(QStringLiteral("model"));
        QVERIFY(combo);
        QCOMPARE(combo->currentText(), label);
        QVERIFY2(combo->toolTip().contains(label), qPrintable(combo->toolTip()));
        QVERIFY2(combo->accessibleName().contains(label), qPrintable(combo->accessibleName()));
        QVERIFY(combo->minimumWidth() >= Theme::instance().px(200));
        QVERIFY(combo->maximumWidth() >= Theme::instance().px(300));
        const int large = combo->findData(QStringLiteral("fake/large"));
        QVERIFY(large >= 0);
        combo->setCurrentIndex(large);
        QTRY_VERIFY_WITH_TIMEOUT(combo->toolTip().contains(QStringLiteral("Fake Large")), 1000);
        QVERIFY(combo->accessibleName().contains(QStringLiteral("Fake Large")));
    }

    // #145: Shift+F10 (and the Menu key) on a focused session tab opens the
    // same context menu as right-click.
    void tabContextMenuOpensWithShiftF10AndMenuKey() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QWidget *tab = w->tabButton(0);
        QVERIFY(tab);
        w->activateWindow();
        tab->setFocus(Qt::TabFocusReason);
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::focusWidget(), tab, 2000);

        auto openWith = [&](bool shiftF10) {
            QStringList seen;
            QTimer poll;
            poll.setInterval(20);
            connect(&poll, &QTimer::timeout, this, [&]() {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu || menu->objectName() != QLatin1String("tabContextMenu")) return;
                for (QAction *a : menu->actions())
                    if (!a->isSeparator()) seen << a->text();
                poll.stop();
                menu->close();
            });
            poll.start();
            if (shiftF10) QTest::keyClick(tab, Qt::Key_F10, Qt::ShiftModifier);
            else QTest::keyClick(tab, Qt::Key_Menu);
            QElapsedTimer waited;
            waited.start();
            while (seen.isEmpty() && waited.elapsed() < 2000) QTest::qWait(20);
            poll.stop();
            return seen;
        };

        const QStringList byShiftF10 = openWith(true);
        QVERIFY2(byShiftF10.join('|').contains(QStringLiteral("Rename")), qPrintable(byShiftF10.join('|')));
        QVERIFY2(byShiftF10.join('|').contains(QStringLiteral("Close Tab")), qPrintable(byShiftF10.join('|')));
        const QStringList byMenuKey = openWith(false);
        QCOMPARE(byMenuKey, byShiftF10);
    }

    // #111 (mid-turn agent exit + auto-reconnect): the failed/dropped turn marks
    // the active tab dot, tooltip and status bar as error; once the session is
    // restored the error clears so the status bar and every dot agree (ready/green).
    void midTurnAgentExitReconnectClearsErrorState() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QString failDot, failState, failTip;
        connect(w->client(), &AcpClient::turnFailed, w.data(), [&](const QString &) {
            failDot = w->tabStatus(0);
            failState = w->stateText();
            if (auto *dot = w->tabButton(0)->findChild<QWidget *>(QStringLiteral("statusDot")))
                failTip = dot->toolTip();
        });
        QVERIFY(w->runCommand(QStringLiteral("slow")));
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isBusy(), 10000);
        auto *proc = w->client()->findChild<QProcess *>();
        QVERIFY2(proc, "active agent has no child process");
        proc->kill();
        QTRY_COMPARE_WITH_TIMEOUT(failDot, QStringLiteral("error"), 30000);
        QVERIFY2(failState.startsWith(QStringLiteral("Error")), qPrintable(failState));
        QVERIFY2(failTip.contains(QStringLiteral("Error")), qPrintable(failTip));

        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("Reconnected — session restored")), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
        auto *dot = w->tabButton(0)->findChild<QWidget *>(QStringLiteral("statusDot"));
        QVERIFY(dot);
        QVERIFY2(!dot->toolTip().contains(QStringLiteral("Error")), qPrintable(dot->toolTip()));
        auto *railCard = w->rail()->findChild<QFrame *>(QStringLiteral("railActive"));
        QVERIFY(railCard);
        auto *railDot = qobject_cast<ui::StatusDot *>(railCard->findChild<QWidget *>(QStringLiteral("statusDot")));
        QVERIFY(railDot);
        QCOMPARE(railDot->state(), QStringLiteral("ok"));

        // A normal failed turn still marks the dot/status, including the
        // sidebar active-session card, and clears on the next successful turn.
        QVERIFY(w->runCommand(QStringLiteral("fail")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("error"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Error")), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(railDot->state(), QStringLiteral("error"), 3000);
        QVERIFY(w->runCommand(QStringLiteral("hello world")));
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(railDot->state(), QStringLiteral("ok"), 3000);
    }

    void backgroundMidTurnAgentExitReconnectClearsErrorState() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->activeTabIndex(), 1);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));
        QString failDot, failTip;
        connect(w->tabClient(0), &AcpClient::turnFailed, w.data(), [&](const QString &) {
            failDot = w->tabStatus(0);
            if (auto *dot = w->tabButton(0)->findChild<QWidget *>(QStringLiteral("statusDot")))
                failTip = dot->toolTip();
        });
        QVERIFY(w->tabClient(0)->sendPrompt(QStringLiteral("slow")));
        QTRY_VERIFY_WITH_TIMEOUT(w->tabClient(0)->isBusy(), 10000);
        auto *proc = w->tabClient(0)->findChild<QProcess *>();
        QVERIFY2(proc, "background agent has no child process");
        proc->kill();
        QTRY_COMPARE_WITH_TIMEOUT(failDot, QStringLiteral("error"), 10000);
        QVERIFY2(failTip.contains(QStringLiteral("Error")), qPrintable(failTip));
        QCOMPARE(w->tabStatus(1), QStringLiteral("ok"));
        QVERIFY(!w->stateText().startsWith(QStringLiteral("Error")));

        QTRY_VERIFY_WITH_TIMEOUT(tabChatText(w.data(), 0).contains(QStringLiteral("Reconnected — session restored")), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(w->tabStatus(0), QStringLiteral("ok"), 10000);
        auto *dot0 = w->tabButton(0)->findChild<QWidget *>(QStringLiteral("statusDot"));
        QVERIFY(dot0);
        QVERIFY2(!dot0->toolTip().contains(QStringLiteral("Error")), qPrintable(dot0->toolTip()));
    }

    // #143: at the documented minimum 720x480 size with the default 12 px
    // base font (with and without the Files panel) no status/composer/preview
    // text is clipped mid-character, the welcome heading/cards fit, and the
    // responsive shell gives the centre column enough room.
    void minimumWindowLayoutElidesInsteadOfClipping() {
        const double oldScale = Theme::instance().scale();
        QFont baseFont = qApp->font();
        baseFont.setPixelSize(12);
        qApp->setFont(baseFont);
        Theme::instance().apply(qApp);
        Theme::instance().setScale(1.0);
        // Make sure the effective base font is the default 12 px even when
        // another test already installed the theme with a different base.
        const int baseNow = Theme::instance().px(13);
        if (baseNow != 12) {
            const double target = 12.0 / qMax(1, baseNow);
            Theme::instance().setScale(qBound(0.85, target, 1.6));
        }
        QCOMPARE(Theme::instance().px(13), 12);
        QSettings().setValue(QStringLiteral("view/sidebar"), true);
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_MODEL_LABEL='Custom endpoint · Qwen4-35B-A3B-ablate2way' "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        // Use the exact welcome copy from the QA report (4 action cards) so
        // the heading wraps and the right-hand cards are exercised.
        const QList<ChatPane::QuickAction> welcomeActions{
            {QStringLiteral("app:new-session"), QStringLiteral("New Session"),
             QStringLiteral("Start fresh in project"), QStringLiteral("message-square-plus"), QString()},
            {QStringLiteral("app:workspace"), QStringLiteral("Choose Folder"),
             QStringLiteral("Pick where Hermes works"), QStringLiteral("folder-open"), QString()},
            {QStringLiteral("app:settings"), QStringLiteral("Settings"),
             QStringLiteral("Theme, model and setup"), QStringLiteral("settings"), QString()},
            {QStringLiteral("app:palette"), QStringLiteral("Browse Commands"),
             QStringLiteral("Every Hermes command"), QStringLiteral("command"), QString()},
        };
        w->chat()->setEmptyState(QStringLiteral("What should Hermes work on?"),
                                 QStringLiteral("Type a message to start a session, or pick an action."),
                                 welcomeActions);
        const QByteArray shotDir = qgetenv("CONSIGLIO_TEST_SHOTS");
        auto saveShot = [&](const QString &name) {
            if (!shotDir.isEmpty()) w->grab().save(QString::fromLocal8Bit(shotDir) + QLatin1Char('/') + name + QStringLiteral(".png"));
        };
        w->resize(720, 480);
        QTest::qWait(150);
        saveShot(QStringLiteral("min-720"));
        QCOMPARE(w->width(), 720);
        QCOMPARE(w->height(), 480);
        QVERIFY(w->rail());
        QVERIFY2(w->rail()->isVisible(), "sidebar should stay visible at 720x480 with Files closed");
        QCOMPARE(w->rail()->width(), Theme::instance().px(268));

        auto fitsOrElides = [](QLabel *label, const QString &what) {
            QVERIFY2(label, qPrintable(what));
            const QString full = label->property("testFullText").toString();
            const QFontMetrics fm(label->font());
            const int avail = label->contentsRect().width();
            QVERIFY2(fm.horizontalAdvance(label->text()) <= avail + 1,
                     qPrintable(what + QStringLiteral(" text clipped: ") + label->text()
                                + QStringLiteral(" width ") + QString::number(avail)));
            if (!full.isEmpty() && fm.horizontalAdvance(full) > avail)
                QVERIFY2(label->text().contains(QStringLiteral("…")),
                         qPrintable(what + QStringLiteral(" not elided: ") + label->text()));
        };

        auto *state = w->findChild<QLabel *>(QStringLiteral("statusState"));
        auto *stateElided = qobject_cast<ui::ElidedLabel *>(state);
        QVERIFY(stateElided);
        state->setProperty("testFullText", stateElided->fullText());
        QVERIFY(stateElided->fullText().startsWith(QStringLiteral("Ready")));
        fitsOrElides(state, QStringLiteral("statusState"));
        QVERIFY(state->mapTo(w.data(), QPoint(state->width(), 0)).x() <= w->width());

        auto *model = w->findChild<QLabel *>(QStringLiteral("statusModel"));
        auto *modelElided = qobject_cast<ui::ElidedLabel *>(model);
        QVERIFY(modelElided);
        model->setProperty("testFullText", modelElided->fullText());
        fitsOrElides(model, QStringLiteral("statusModel"));
        QVERIFY(model->mapTo(w.data(), QPoint(model->width(), 0)).x() <= w->width());

        auto *hint = w->chat()->findChild<QLabel *>(QStringLiteral("composerHint"));
        auto *hintElided = qobject_cast<ui::ElidedLabel *>(hint);
        QVERIFY(hintElided);
        hint->setProperty("testFullText", hintElided->fullText());
        fitsOrElides(hint, QStringLiteral("composerHint"));

        auto *placeholder = w->chat()->findChild<QLabel *>(QStringLiteral("composerPlaceholder"));
        auto *placeholderElided = qobject_cast<ui::ElidedLabel *>(placeholder);
        QVERIFY(placeholderElided);
        placeholder->setProperty("testFullText", placeholderElided->fullText());
        fitsOrElides(placeholder, QStringLiteral("composerPlaceholder"));

        auto checkCentralChildren = [&](const QString &what) {
            auto *central = w->centralWidget();
            QVERIFY(central->width() <= w->width());
            for (QWidget *child : central->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
                if (!child->isVisible()) continue;
                const QRect r(child->mapTo(central, QPoint(0, 0)), child->size());
                QVERIFY2(r.right() <= central->width(),
                         qPrintable(QStringLiteral("%1 overflows by %2 px %3")
                                        .arg(child->objectName()).arg(r.right() - central->width()).arg(what)));
            }
        };
        auto checkWelcomeGeometry = [&](bool requireAllInViewport, const QString &what) {
            auto *emptyScroll = w->chat()->findChild<QScrollArea *>(QStringLiteral("emptyStateScroll"));
            QVERIFY(emptyScroll);
            auto *title = w->chat()->findChild<QLabel *>(QStringLiteral("emptyTitle"));
            QVERIFY(title);
            QCOMPARE(title->text(), QStringLiteral("What should Hermes work on?"));
            const QRect titleRect(title->mapTo(emptyScroll->viewport(), QPoint(0, 0)), title->size());
            QVERIFY2(titleRect.left() >= 0 && titleRect.right() <= emptyScroll->viewport()->width(),
                     qPrintable(QStringLiteral("welcome heading clipped horizontally at 720x480 %1: %2..%3 viewport %4")
                                    .arg(what).arg(titleRect.left()).arg(titleRect.right())
                                    .arg(emptyScroll->viewport()->width())));
            const QRect textRect = title->fontMetrics().boundingRect(
                QRect(0, 0, title->contentsRect().width(), 100000),
                Qt::TextWordWrap | Qt::AlignCenter, title->text());
            QVERIFY2(textRect.width() <= title->contentsRect().width() + 1
                         && textRect.height() <= title->contentsRect().height() + 2,
                     qPrintable(QStringLiteral("welcome heading text clipped %1: %2x%3 in %4x%5")
                                    .arg(what).arg(textRect.width()).arg(textRect.height())
                                    .arg(title->contentsRect().width()).arg(title->contentsRect().height())));
            int visibleCards = 0;
            for (QPushButton *card : w->chat()->findChildren<QPushButton *>(QStringLiteral("emptyAction"))) {
                if (!card->isVisible()) continue;
                ++visibleCards;
                const QRect inViewport(card->mapTo(emptyScroll->viewport(), QPoint(0, 0)), card->size());
                QVERIFY2(inViewport.left() >= 0 && inViewport.right() <= emptyScroll->viewport()->width(),
                         qPrintable(QStringLiteral("welcome card clipped horizontally at 720x480 %1: %2 (%3..%4 vs %5)")
                                        .arg(what).arg(card->accessibleName()).arg(inViewport.left())
                                        .arg(inViewport.right()).arg(emptyScroll->viewport()->width())));
                if (requireAllInViewport) {
                    QVERIFY2(emptyScroll->viewport()->rect().contains(inViewport),
                             qPrintable(QStringLiteral("welcome card clipped at 720x480 %1: %2")
                                            .arg(what, card->accessibleName())));
                }
            }
            QCOMPARE(visibleCards, 4);
        };

        checkCentralChildren(QStringLiteral("with Files closed"));
        checkWelcomeGeometry(true, QStringLiteral("with Files closed"));

        // Open the Files panel at the same minimum size: the rail steps aside
        // so the centre column gets enough width for the welcome cards.
        QAction *files = w->action(QStringLiteral("app:files"));
        QVERIFY(files);
        files->trigger();
        QVERIFY(w->filesPane()->isVisible());
        QTest::qWait(200);
        saveShot(QStringLiteral("min-720-files"));
        QCOMPARE(w->width(), 720);
        QCOMPARE(w->height(), 480);
        QVERIFY2(!w->rail()->isVisible(),
                 "sidebar should auto-hide when the Files panel opens at 720x480");
        checkCentralChildren(QStringLiteral("with Files open"));
        checkWelcomeGeometry(true, QStringLiteral("with Files open"));
        state->setProperty("testFullText", stateElided->fullText());
        fitsOrElides(state, QStringLiteral("statusState (Files)"));
        hint->setProperty("testFullText", hintElided->fullText());
        fitsOrElides(hint, QStringLiteral("composerHint (Files)"));
        placeholder->setProperty("testFullText", placeholderElided->fullText());
        fitsOrElides(placeholder, QStringLiteral("composerPlaceholder (Files)"));
        auto *previewTitle = w->filesPane()->findChild<QLabel *>(QStringLiteral("filePreviewTitle"));
        QVERIFY(previewTitle);
        QVERIFY(qobject_cast<ui::ElidedLabel *>(previewTitle));
        QVERIFY(previewTitle->contentsRect().width() <= w->filesPane()->width());
        // The centre column still gets usable room and no hidden horizontal
        // overflow: the chat's own minimum width fits inside its geometry.
        QVERIFY2(w->chat()->minimumSizeHint().width() <= w->chat()->width(),
                 qPrintable(QStringLiteral("chat min width %1 > %2")
                                .arg(w->chat()->minimumSizeHint().width()).arg(w->chat()->width())));

        // Even if the user explicitly keeps the sidebar visible while the
        // Files panel is open at 720x480, nothing is hard-clipped: the welcome
        // cards go single-column and scroll, and the heading/placeholder fit.
        QAction *sidebar = w->action(QStringLiteral("app:sidebar"));
        QVERIFY(sidebar);
        QVERIFY(sidebar->isChecked());
        sidebar->trigger();               // hide
        QVERIFY(!sidebar->isChecked());
        sidebar->trigger();               // explicitly show
        QVERIFY(sidebar->isChecked());
        QVERIFY(w->rail()->isVisible());
        QTest::qWait(200);
        saveShot(QStringLiteral("min-720-files-sidebar"));
        QCOMPARE(w->width(), 720);
        QCOMPARE(w->height(), 480);
        checkCentralChildren(QStringLiteral("with Files + sidebar visible"));
        checkWelcomeGeometry(false, QStringLiteral("with Files + sidebar visible"));
        hint->setProperty("testFullText", hintElided->fullText());
        fitsOrElides(hint, QStringLiteral("composerHint (Files+sidebar)"));
        placeholder->setProperty("testFullText", placeholderElided->fullText());
        fitsOrElides(placeholder, QStringLiteral("composerPlaceholder (Files+sidebar)"));
        QVERIFY2(w->chat()->minimumSizeHint().width() <= w->chat()->width(),
                 qPrintable(QStringLiteral("chat min width %1 > %2 with sidebar+files")
                                .arg(w->chat()->minimumSizeHint().width()).arg(w->chat()->width())));

        // Wider windows stay sane and keep the un-elided status text.
        files->trigger();
        w->resize(1280, 800);
        QTest::qWait(150);
        checkCentralChildren(QStringLiteral("at 1280x800"));
        QVERIFY(!state->text().contains(QStringLiteral("…")));
        QCOMPARE(state->text(), stateElided->fullText());
        saveShot(QStringLiteral("min-1280"));
        w->resize(1920, 1200);
        QTest::qWait(150);
        checkCentralChildren(QStringLiteral("at 1920x1200"));
        QCOMPARE(state->text(), stateElided->fullText());
        QVERIFY(w->rail()->isVisible());
        saveShot(QStringLiteral("min-1920"));
        Theme::instance().setScale(oldScale);
    }

    // #144: painted buttons and lists show a visible focus ring in both themes.
    void focusRingVisibleOnButtonsAndLists() {
        const Theme::Mode oldMode = Theme::instance().mode();
        const double oldScale = Theme::instance().scale();
        QFont baseFont = qApp->font();
        baseFont.setPixelSize(13);
        qApp->setFont(baseFont);
        Theme::instance().apply(qApp);
        Theme::instance().setScale(1.0);
        auto changedPixels = [](const QImage &a, const QImage &b) {
            if (a.size() != b.size()) return -1;
            int n = 0;
            for (int y = 0; y < a.height(); ++y)
                for (int x = 0; x < a.width(); ++x)
                    if (a.pixel(x, y) != b.pixel(x, y)) ++n;
            return n;
        };
        for (Theme::Mode mode : {Theme::Mode::Dark, Theme::Mode::Light}) {
            Theme::instance().setMode(mode);
            QWidget host;
            auto *layout = new QVBoxLayout(&host);
            auto *btn = new QPushButton(QStringLiteral("Focus me"), &host);
            btn->setFixedSize(160, 40);
            layout->addWidget(btn);
            auto *list = new QListWidget(&host);
            list->addItem(QStringLiteral("One"));
            list->addItem(QStringLiteral("Two"));
            list->setFixedSize(200, 100);
            layout->addWidget(list);
            host.resize(240, 200);
            host.show();
            host.activateWindow();
            QTest::qWait(100);

            list->setFocus();
            QTRY_COMPARE_WITH_TIMEOUT(QApplication::focusWidget(), list, 2000);
            QTest::qWait(80);
            const QImage btnUnfocused = btn->grab().toImage();
            const QImage listFocused = list->grab().toImage();

            btn->setFocus();
            QTRY_COMPARE_WITH_TIMEOUT(QApplication::focusWidget(), btn, 2000);
            QTest::qWait(80);
            const QImage btnFocused = btn->grab().toImage();
            const QImage listUnfocused = list->grab().toImage();

            QVERIFY2(changedPixels(btnUnfocused, btnFocused) > 20,
                     qPrintable(QStringLiteral("button focus ring not visible in mode %1")
                                    .arg(int(mode))));
            QVERIFY2(changedPixels(listFocused, listUnfocused) > 20,
                     qPrintable(QStringLiteral("list focus ring not visible in mode %1")
                                    .arg(int(mode))));
            host.close();
        }
        Theme::instance().setMode(oldMode);
        Theme::instance().setScale(oldScale);
    }

    // #156: selecting transcript text shows the floating action bubble;
    // "Add to chat" puts an attributed quote above the composer and the sent
    // prompt carries the quote plus the user's own follow-up.
    void selectionBubbleQuotesIntoPrompt() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(findBlock(w->chat(), ChatBlock::Agent, QStringLiteral("Hello, world")) != nullptr, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy() && idle(w.data()), 10000);

        ChatBlock *agent = findBlock(w->chat(), ChatBlock::Agent, QStringLiteral("Hello, world"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QTest::qWait(60);

        // An empty selection never shows the bubble.
        QTextCursor empty(body->document());
        empty.setPosition(0);
        body->setTextCursor(empty);
        QTest::qWait(30);
        QVERIFY(!w->chat()->isSelectionBubbleVisible());

        // Selecting non-empty transcript text shows the action bubble.
        QVERIFY(selectInEdit(body, QStringLiteral("Hello, world")));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        QWidget *bubble = w->chat()->selectionBubble();
        QVERIFY(bubble);
        QVERIFY(w->chat()->selectionBubbleBounds().isValid());
        const QRect chatRect(w->chat()->mapTo(w->chat(), QPoint(0, 0)), w->chat()->size());
        QVERIFY2(chatRect.contains(w->chat()->selectionBubbleBounds()),
                 qPrintable(QStringLiteral("bubble %1,%2 %3x%4 escapes chat %5x%6")
                                .arg(w->chat()->selectionBubbleBounds().x())
                                .arg(w->chat()->selectionBubbleBounds().y())
                                .arg(w->chat()->selectionBubbleBounds().width())
                                .arg(w->chat()->selectionBubbleBounds().height())
                                .arg(chatRect.width()).arg(chatRect.height())));
        QVERIFY2(!w->chat()->selectionBubbleBounds().intersects(w->chat()->selectedTextBounds()),
                 "bubble overlaps the selected text");
        QCOMPARE(w->chat()->selectedText(), QStringLiteral("Hello, world"));
        auto *quoteBtn = bubble->findChild<QPushButton *>(QStringLiteral("selectionBubbleQuote"));
        auto *copyBtn = bubble->findChild<QPushButton *>(QStringLiteral("selectionBubbleCopy"));
        QVERIFY(quoteBtn && copyBtn);
        QVERIFY(!quoteBtn->accessibleName().isEmpty());
        QVERIFY(!quoteBtn->toolTip().isEmpty());
        QVERIFY(!copyBtn->accessibleName().isEmpty());
        QVERIFY(!copyBtn->toolTip().isEmpty());
        QVERIFY(quoteBtn->minimumHeight() >= Theme::instance().px(30));
        QVERIFY(quoteBtn->height() > 0);

        // Primary action: inserts an attributed quote block into the composer.
        quoteBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(!w->chat()->isSelectionBubbleVisible(), 2000);
        QVERIFY(w->chat()->hasQuote());
        QVERIFY(w->chat()->quoteText().contains(QStringLiteral("Hello, world")));
        QCOMPARE(w->chat()->quoteAttribution(), QStringLiteral("From assistant"));
        auto *quoteBar = w->chat()->findChild<QFrame *>(QStringLiteral("composerQuote"));
        QVERIFY(quoteBar);
        QVERIFY(quoteBar->isVisible());
        auto *attrLabel = quoteBar->findChild<QLabel *>(QStringLiteral("quoteAttribution"));
        QVERIFY(attrLabel);
        QCOMPARE(attrLabel->text(), QStringLiteral("From assistant"));
        auto *input = w->chat()->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        QVERIFY(w->chat()->composerText().isEmpty());

        // Clicking Add to chat again with the same selection must not duplicate.
        QVERIFY(selectInEdit(body, QStringLiteral("Hello, world")));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        quoteBtn->click();
        QCOMPARE(countOf(w->chat()->quoteText(), QStringLiteral("Hello, world")), 1);

        // Type a follow-up and send: prompt contains quote + user text.
        input->setPlainText(QStringLiteral("What should I do next?"));
        input->moveCursor(QTextCursor::End);
        const int before = logged(QStringLiteral("session/prompt")).size();
        QToolButton *sendBtn = w->chat()->findChild<QToolButton *>(QStringLiteral("sendButton"));
        QVERIFY(sendBtn);
        QVERIFY(sendBtn->isEnabled());
        sendBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(logged(QStringLiteral("session/prompt")).size() > before, 5000);
        const QString sent = promptText(logged(QStringLiteral("session/prompt")).last());
        QVERIFY2(sent.contains(QStringLiteral("> From assistant:")), qPrintable(sent));
        QVERIFY2(sent.contains(QStringLiteral("> Hello, world")), qPrintable(sent));
        QVERIFY2(sent.contains(QStringLiteral("What should I do next?")), qPrintable(sent));
        QVERIFY2(sent.indexOf(QStringLiteral("> From assistant:")) < sent.indexOf(QStringLiteral("What should I do next?")),
                 qPrintable(sent));
        // Composer and quote block are cleared once the prompt was accepted.
        QTRY_VERIFY_WITH_TIMEOUT(!w->chat()->hasQuote(), 2000);
        QVERIFY(!quoteBar->isVisible());
        QVERIFY(w->chat()->composerText().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy() && idle(w.data()), 10000);
    }

    // #156: Copy keeps the selection/focus and does not quote.
    void selectionBubbleCopyKeepsSelection() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(findBlock(w->chat(), ChatBlock::Agent, QStringLiteral("Hello, world")) != nullptr, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy() && idle(w.data()), 10000);
        ChatBlock *agent = findBlock(w->chat(), ChatBlock::Agent, QStringLiteral("Hello, world"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QTest::qWait(60);
        QVERIFY(selectInEdit(body, QStringLiteral("Hello, world")));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        QApplication::clipboard()->clear();
        auto *copyBtn = w->chat()->selectionBubble()->findChild<QPushButton *>(QStringLiteral("selectionBubbleCopy"));
        QVERIFY(copyBtn);
        copyBtn->click();
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), QStringLiteral("Hello, world"), 2000);
        QVERIFY(!w->chat()->hasQuote());
        QCOMPARE(body->textCursor().selectedText(), QStringLiteral("Hello, world"));
        QTRY_VERIFY_WITH_TIMEOUT(body->hasFocus(), 2000);

        // Selecting in the composer itself never opens the transcript bubble.
        QTest::keyClick(body, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!w->chat()->isSelectionBubbleVisible(), 2000);
        auto *input = w->chat()->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setPlainText(QStringLiteral("composer words"));
        QTextCursor ic(input->document());
        ic.setPosition(0);
        ic.setPosition(8, QTextCursor::KeepAnchor);
        input->setTextCursor(ic);
        QTest::qWait(60);
        QVERIFY(!w->chat()->isSelectionBubbleVisible());
        input->clear();
    }

    // #156: Esc, click-away and scrolling dismiss the bubble.
    void selectionBubbleDismissesOnEscClickAwayAndScroll() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("hello world"));
        QTRY_VERIFY_WITH_TIMEOUT(findBlock(w->chat(), ChatBlock::Agent, QStringLiteral("Hello, world")) != nullptr, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy() && idle(w.data()), 10000);
        ChatBlock *agent = findBlock(w->chat(), ChatBlock::Agent, QStringLiteral("Hello, world"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QTest::qWait(60);

        // Esc dismisses the bubble.
        QVERIFY(selectInEdit(body, QStringLiteral("Hello, world")));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        QTest::keyClick(body, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!w->chat()->isSelectionBubbleVisible(), 2000);

        // Click-away (in the composer) dismisses the bubble.
        QVERIFY(selectInEdit(body, QStringLiteral("Hello, world")));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        auto *input = w->chat()->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        QTest::mouseClick(input, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!w->chat()->isSelectionBubbleVisible(), 2000);

        // Scrolling dismisses the bubble.
        for (int i = 0; i < 24; ++i)
            w->chat()->appendNotice(QStringLiteral("scroll filler line %1 ").arg(i) + QString(180, QLatin1Char('x')));
        QTest::qWait(100);
        QVERIFY(selectInEdit(body, QStringLiteral("Hello, world")));
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        auto *scroll = w->chat()->findChild<QScrollArea *>(QStringLiteral("conversationScroll"));
        QVERIFY(scroll && scroll->verticalScrollBar());
        QTRY_VERIFY_WITH_TIMEOUT(scroll->verticalScrollBar()->maximum() > 0, 5000);
        const int v = scroll->verticalScrollBar()->value();
        scroll->verticalScrollBar()->setValue(v > 0 ? 0 : 1);
        QTRY_VERIFY_WITH_TIMEOUT(!w->chat()->isSelectionBubbleVisible(), 2000);
    }

    // #156: quote block can be removed/cancelled and follows theme switches.
    void quoteBlockRemovableCancellableAndThemeAware() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        auto *chat = w->chat();
        chat->setQuote(QStringLiteral("line one\nline two"), QStringLiteral("From assistant"));
        QVERIFY(chat->hasQuote());
        auto *quoteBar = chat->findChild<QFrame *>(QStringLiteral("composerQuote"));
        QVERIFY(quoteBar && quoteBar->isVisible());
        auto *removeBtn = quoteBar->findChild<QToolButton *>(QStringLiteral("quoteRemove"));
        QVERIFY(removeBtn);
        QVERIFY(!removeBtn->accessibleName().isEmpty());
        QVERIFY(!removeBtn->toolTip().isEmpty());

        // Theme switch keeps the quote block (and its styling) alive.
        const Theme::Mode oldMode = Theme::instance().mode();
        for (Theme::Mode mode : {Theme::Mode::Light, Theme::Mode::Dark}) {
            Theme::instance().setMode(mode);
            QTest::qWait(50);
            QVERIFY(chat->hasQuote());
            QVERIFY(quoteBar->isVisible());
        }
        Theme::instance().setMode(oldMode);

        removeBtn->click();
        QVERIFY(!chat->hasQuote());
        QVERIFY(!quoteBar->isVisible());

        // Esc in the composer cancels a pending quote without touching text.
        auto *input = chat->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setPlainText(QStringLiteral("my draft"));
        chat->setQuote(QStringLiteral("draft quote"), QStringLiteral("From you"));
        QVERIFY(chat->hasQuote());
        QTest::keyClick(input, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!chat->hasQuote(), 2000);
        QCOMPARE(chat->composerText(), QStringLiteral("my draft"));
        input->clear();
    }

    // #156: selecting in a user bubble attributes the quote "From you".
    void userBubbleSelectionQuotesWithUserAttribution() {
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        emit w->chat()->promptSubmitted(QStringLiteral("alpha beta gamma"));
        QTRY_VERIFY_WITH_TIMEOUT(findBlock(w->chat(), ChatBlock::User, QStringLiteral("alpha beta gamma")) != nullptr, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isBusy() && idle(w.data()), 10000);
        ChatBlock *user = findBlock(w->chat(), ChatBlock::User, QStringLiteral("alpha beta gamma"));
        QVERIFY(user);
        auto *label = user->findChild<QLabel *>(QStringLiteral("userBubbleText"));
        QVERIFY(label);
        QTest::qWait(100);
        const int h = label->height();
        const int wd = label->width();
        QVERIFY(h > 0 && wd > 10);
        const QPointF p1(2, h / 2.0);
        const QPointF p2(wd - 2, h / 2.0);
        QMouseEvent press(QEvent::MouseButtonPress, p1, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(label, &press);
        QMouseEvent move(QEvent::MouseMove, p2, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(label, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, p2, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(label, &release);
        QTRY_VERIFY_WITH_TIMEOUT(!label->selectedText().isEmpty(), 2000);
        QTRY_VERIFY_WITH_TIMEOUT(w->chat()->isSelectionBubbleVisible(), 2000);
        auto *quoteBtn = w->chat()->selectionBubble()->findChild<QPushButton *>(QStringLiteral("selectionBubbleQuote"));
        QVERIFY(quoteBtn);
        quoteBtn->click();
        QVERIFY(w->chat()->hasQuote());
        QCOMPARE(w->chat()->quoteAttribution(), QStringLiteral("From you"));
        auto *attrLabel = w->chat()->findChild<QLabel *>(QStringLiteral("quoteAttribution"));
        QVERIFY(attrLabel);
        QCOMPARE(attrLabel->text(), QStringLiteral("From you"));
    }

    // #169: rendered markdown links show pointer cursor + tooltip and a plain
    // left click opens the exact URL through the injectable opener.
    void chatLinkClickOpensWithHoverCursorAndTooltip() {
        ui::setExternalUrlOpener({});
        struct Reset { ~Reset() { ui::setExternalUrlOpener({}); } } reset;
        QList<QUrl> opened;
        ui::setExternalUrlOpener([&](const QUrl &u) { opened << u; return true; });

        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        QTest::qWait(50);
        const QString url = QStringLiteral("https://example.com/docs?q=1#top");
        const QString mail = QStringLiteral("mailto:help@example.com");
        chat.appendAgentReply(QStringLiteral("See [Guide](%1) and [Mail](%2).").arg(url, mail));
        QTest::qWait(60);

        ChatBlock *agent = findBlock(&chat, ChatBlock::Agent, QStringLiteral("Guide"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);

        // Markdown yields anchors with the exact href, styled as links.
        QStringList hrefs;
        bool underlined = false;
        for (QTextBlock b = body->document()->begin(); b.isValid(); b = b.next()) {
            for (auto it = b.begin(); !it.atEnd(); ++it) {
                const QTextFragment f = it.fragment();
                if (!f.isValid() || !f.charFormat().isAnchor()) continue;
                hrefs << f.charFormat().anchorHref();
                if (f.charFormat().fontUnderline()) underlined = true;
            }
        }
        QVERIFY2(hrefs.contains(url), qPrintable(hrefs.join('|')));
        QVERIFY2(hrefs.contains(mail), qPrintable(hrefs.join('|')));
        QVERIFY(underlined);

        const QPoint pt = linkPoint(body, url);
        QVERIFY2(!pt.isNull(), "no point found on the rendered link");
        QCOMPARE(agent->linkAt(pt), url);
        QWidget *vp = body->viewport();

        // Hover: pointing-hand cursor + URL tooltip.
        QMouseEvent hover(QEvent::MouseMove, pt, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &hover);
        QTRY_COMPARE_WITH_TIMEOUT(vp->cursor().shape(), Qt::PointingHandCursor, 1500);
        QCOMPARE(vp->toolTip(), url);

        // Plain left click opens exactly once with the exact URL.
        QMouseEvent press(QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &release);
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 1500);
        QCOMPARE(opened.last(), QUrl(url));

        // mailto links are safe and open through the same path.
        const QPoint mpt = linkPoint(body, mail);
        QVERIFY(!mpt.isNull());
        QMouseEvent mp(QEvent::MouseButtonPress, mpt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &mp);
        QMouseEvent mr(QEvent::MouseButtonRelease, mpt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &mr);
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 2, 1500);
        QCOMPARE(opened.last(), QUrl(mail));

        // Leaving clears the hover tooltip.
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(vp, &leave);
        QTRY_VERIFY_WITH_TIMEOUT(vp->toolTip().isEmpty(), 1500);
    }

    // #169: dragging a selection across a link never opens it; the selection
    // quote bubble still appears and works.
    void chatLinkDragSelectionDoesNotOpen() {
        ui::setExternalUrlOpener({});
        struct Reset { ~Reset() { ui::setExternalUrlOpener({}); } } reset;
        QList<QUrl> opened;
        ui::setExternalUrlOpener([&](const QUrl &u) { opened << u; return true; });

        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        QTest::qWait(50);
        const QString url = QStringLiteral("https://example.com/drag");
        chat.appendAgentReply(QStringLiteral("Read [Documentation](%1) carefully.").arg(url));
        QTest::qWait(60);

        ChatBlock *agent = findBlock(&chat, ChatBlock::Agent, QStringLiteral("Documentation"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        const QPoint pt = linkPoint(body, url);
        QVERIFY(!pt.isNull());
        QWidget *vp = body->viewport();

        // Press on the link, drag across its text, release.
        QMouseEvent press(QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press);
        const QPoint to(pt.x() + 40, pt.y());
        QMouseEvent move(QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &move);
        QMouseEvent move2(QEvent::MouseMove, to + QPoint(10, 0), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &move2);
        QMouseEvent release(QEvent::MouseButtonRelease, to + QPoint(10, 0), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &release);
        QTest::qWait(80);

        QVERIFY(opened.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(body->textCursor().hasSelection(), 2000);
        const QString selected = body->textCursor().selectedText().trimmed();
        QVERIFY2(!selected.isEmpty(), "drag produced no selection");
        QTRY_VERIFY_WITH_TIMEOUT(chat.isSelectionBubbleVisible(), 2000);
        auto *quoteBtn = chat.selectionBubble()
            ? chat.selectionBubble()->findChild<QPushButton *>(QStringLiteral("selectionBubbleQuote")) : nullptr;
        QVERIFY(quoteBtn);
        quoteBtn->click();
        QVERIFY(chat.hasQuote());
        QCOMPARE(chat.quoteText(), selected);
        QCOMPARE(chat.quoteAttribution(), QStringLiteral("From assistant"));
        QVERIFY(opened.isEmpty());
    }

    // #169: right-clicking a link opens the link menu without opening the
    // browser; Open/Copy/Quote work, with visible copy confirmation and quote
    // carried into the sent prompt.
    void chatLinkContextMenuActions() {
        ui::setExternalUrlOpener({});
        struct Reset { ~Reset() { ui::setExternalUrlOpener({}); } } reset;

        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        QTest::qWait(50);
        const QString url = QStringLiteral("https://example.com/right-click?x=2");
        chat.appendAgentReply(QStringLiteral("Link: [Example](%1).").arg(url));
        QTest::qWait(60);

        ChatBlock *agent = findBlock(&chat, ChatBlock::Agent, QStringLiteral("Example"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        const QPoint pt = linkPoint(body, url);
        QVERIFY(!pt.isNull());
        QWidget *vp = body->viewport();

        QList<QUrl> opened;
        ui::setExternalUrlOpener([&](const QUrl &u) { opened << u; return true; });

        // Real right-click event opens the popup and never calls the opener.
        QContextMenuEvent ce(QContextMenuEvent::Mouse, pt, vp->mapToGlobal(pt));
        QApplication::sendEvent(vp, &ce);
        QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<QMenu *>(QApplication::activePopupWidget()) != nullptr, 2000);
        auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(popup);
        QCOMPARE(popup->objectName(), QStringLiteral("linkContextMenu"));
        QVERIFY(popup->accessibleName() == QStringLiteral("Link actions"));
        QVERIFY(actionByData(popup, QStringLiteral("linkOpen")));
        QVERIFY(actionByData(popup, QStringLiteral("linkCopy")));
        QVERIFY(actionByData(popup, QStringLiteral("linkQuote")));
        QVERIFY(actionByData(popup, QStringLiteral("copySelection")));
        QVERIFY(opened.isEmpty());
        popup->close();
        QTest::qWait(60);
        QVERIFY(opened.isEmpty());

        // Menu actions, built directly so they don't block.
        QMenu *menu = agent->linkContextMenu(url, agent);
        QAction *open = actionByData(menu, QStringLiteral("linkOpen"));
        QAction *copy = actionByData(menu, QStringLiteral("linkCopy"));
        QAction *quote = actionByData(menu, QStringLiteral("linkQuote"));
        QAction *copySel = actionByData(menu, QStringLiteral("copySelection"));
        QVERIFY(open && copy && quote && copySel);
        QVERIFY(open->isEnabled());
        QVERIFY(!open->toolTip().isEmpty());
        QVERIFY(!copy->toolTip().isEmpty());
        QVERIFY(!quote->toolTip().isEmpty());
        QVERIFY(!copySel->isEnabled());

        // Open calls the opener with the exact URL (no browser launched).
        open->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 1500);
        QCOMPARE(opened.last(), QUrl(url));

        // Copy puts the exact URL on the clipboard and shows confirmation.
        QApplication::clipboard()->clear();
        copy->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(QApplication::clipboard()->text(), url, 1500);
        auto *toast = chat.findChild<QLabel *>(QStringLiteral("linkCopiedToast"));
        QVERIFY(toast);
        QVERIFY(toast->isVisible());
        QVERIFY(!toast->accessibleName().isEmpty());

        // Quote inserts a removable quote into the composer and the prompt
        // carries the link.
        quote->trigger();
        QVERIFY(chat.hasQuote());
        QCOMPARE(chat.quoteText(), url);
        QCOMPARE(chat.quoteAttribution(), QStringLiteral("Link"));
        auto *quoteBar = chat.findChild<QFrame *>(QStringLiteral("composerQuote"));
        QVERIFY(quoteBar && quoteBar->isVisible());
        auto *removeBtn = quoteBar->findChild<QToolButton *>(QStringLiteral("quoteRemove"));
        QVERIFY(removeBtn);

        QString sent;
        connect(&chat, &ChatPane::promptSubmitted, &chat, [&](const QString &text) { sent = text; });
        auto *input = chat.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        input->setPlainText(QStringLiteral("What does this say?"));
        input->moveCursor(QTextCursor::End);
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!sent.isEmpty(), 2000);
        QVERIFY2(sent.contains(QStringLiteral("> Link:")), qPrintable(sent));
        QVERIFY2(sent.contains(QStringLiteral("> ") + url), qPrintable(sent));
        QVERIFY2(sent.contains(QStringLiteral("What does this say?")), qPrintable(sent));
        QVERIFY2(sent.indexOf(QStringLiteral("> Link:")) < sent.indexOf(QStringLiteral("What does this say?")),
                 qPrintable(sent));
        delete menu;
    }

    // #169: unsafe schemes never reach the opener and their Open action is
    // disabled; http/https/mailto remain allowed.
    void chatLinkUnsafeSchemesBlocked() {
        ui::setExternalUrlOpener({});
        struct Reset { ~Reset() { ui::setExternalUrlOpener({}); } } reset;
        for (const QString &bad : {QStringLiteral("javascript:alert(1)"),
                                   QStringLiteral("data:text/html,<b>x</b>"),
                                   QStringLiteral("file:///etc/passwd"),
                                   QStringLiteral("vbscript:msgbox(1)"),
                                   QStringLiteral("ftp://example.com/file"),
                                   QStringLiteral("javascript:void(0)")})
            QVERIFY2(!ui::isSafeExternalUrl(bad), qPrintable(bad));
        QVERIFY(ui::isSafeExternalUrl(QStringLiteral("http://example.com")));
        QVERIFY(ui::isSafeExternalUrl(QStringLiteral("https://example.com/a?b=1")));
        QVERIFY(ui::isSafeExternalUrl(QStringLiteral("mailto:rick@example.com")));
        QVERIFY(!ui::isSafeExternalUrl(QStringLiteral("https://")));
        QVERIFY(!ui::isSafeExternalUrl(QStringLiteral("mailto:")));
        QVERIFY(!ui::isSafeExternalUrl(QStringLiteral("https://example.com/a\nb")));

        QList<QUrl> opened;
        ui::setExternalUrlOpener([&](const QUrl &u) { opened << u; return true; });
        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        QTest::qWait(50);
        chat.appendAgentReply(QStringLiteral(
            "Bad [js](javascript:alert(1)) and [file](file:///etc/passwd) and [data](data:text/html,hi) "
            "but [good](https://safe.example/path)."));
        QTest::qWait(60);
        ChatBlock *agent = findBlock(&chat, ChatBlock::Agent, QStringLiteral("Bad"));
        QVERIFY(agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QWidget *vp = body->viewport();

        // Any unsafe anchors Qt's markdown importer kept must not open on click.
        for (const QString &bad : {QStringLiteral("javascript:alert(1)"),
                                   QStringLiteral("file:///etc/passwd"),
                                   QStringLiteral("data:text/html,hi")}) {
            if (!ui::isSafeExternalUrl(bad)) QVERIFY(!ui::openExternalUrl(bad));
            const QPoint pt = linkPoint(body, bad);
            if (pt.isNull()) continue;
            QMouseEvent press(QEvent::MouseButtonPress, pt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(vp, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, pt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(vp, &release);
            QTest::qWait(40);
        }
        QVERIFY2(opened.isEmpty(), qPrintable(QStringLiteral("unsafe link opened: %1")
                                                 .arg(opened.isEmpty() ? QString() : opened.last().toString())));

        // Menu for an unsafe link disables Open but still allows copy.
        QMenu *menu = agent->linkContextMenu(QStringLiteral("javascript:alert(1)"), agent);
        QAction *open = actionByData(menu, QStringLiteral("linkOpen"));
        QVERIFY(open);
        QVERIFY(!open->isEnabled());
        open->trigger();
        QTest::qWait(40);
        QVERIFY(opened.isEmpty());
        QAction *copy = actionByData(menu, QStringLiteral("linkCopy"));
        QVERIFY(copy);
        copy->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("javascript:alert(1)"));
        delete menu;

        // The safe link still opens.
        const QPoint gp = linkPoint(body, QStringLiteral("https://safe.example/path"));
        QVERIFY(!gp.isNull());
        QMouseEvent press(QEvent::MouseButtonPress, gp, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, gp, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(vp, &release);
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 1500);
        QCOMPARE(opened.last(), QUrl(QStringLiteral("https://safe.example/path")));
    }

    // #160: restored tabs are lazy. Startup builds the tab strip from saved
    // metadata and spawns one agent only for the active tab; background tabs
    // spawn + resume on first selection. Closing a never-selected restored tab
    // spawns nothing.
    void restoredTabsAreLazyUntilActivated() {
        writeWrapper(QStringLiteral("FAKE_ACP_UNIQUE_SESSIONS=1 FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QSettings().remove(QStringLiteral("tabs"));
        QStringList ids;
        {
            QScopedPointer<MainWindow> w(makeWindow());
            QVERIFY(waitDiscovered(w.data()));
            QVERIFY(w->runCommand(QStringLiteral("/title Tab 0")));
            QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(0), QStringLiteral("Tab 0"), 8000);
            ids << w->tabClient(0)->sessionId();
            QVERIFY(!ids.last().isEmpty());
            for (int i = 1; i < 5; ++i) {
                QVERIFY(w->newTab());
                QVERIFY(waitTabReady(w.data(), i));
                QVERIFY(w->runCommand(QStringLiteral("/title Tab %1").arg(i)));
                QTRY_COMPARE_WITH_TIMEOUT(w->tabTitle(i), QStringLiteral("Tab %1").arg(i), 8000);
                ids << w->tabClient(i)->sessionId();
                QVERIFY(!ids.last().isEmpty());
            }
            w->activateTab(2);
            QCOMPARE(QSettings().value(QStringLiteral("tabs/open")).toStringList(), ids);
            QCOMPARE(QSettings().value(QStringLiteral("tabs/active")).toInt(), 2);
            w->close();
        }
        QCOMPARE(ids.size(), 5);
        QFile::remove(m_log);
        QScopedPointer<MainWindow> w2(makeWindow());
        QTRY_COMPARE_WITH_TIMEOUT(w2->tabCount(), 5, 15000);
        QCOMPARE(w2->activeTabIndex(), 2);
        for (int i = 0; i < 5; ++i)
            QCOMPARE(w2->tabTitle(i), QStringLiteral("Tab %1").arg(i));
        QVERIFY(waitTabReady(w2.data(), 2));
        QCOMPARE(w2->tabClient(2)->sessionId(), ids.at(2));
        QVERIFY(!w2->tabRestoring(2));
        // Only the active restored tab spawned a process and resumed.
        QTest::qWait(150);
        QCOMPARE(logged(QStringLiteral("initialize")).size(), 1);
        QCOMPARE(logged(QStringLiteral("session/resume")).size(), 1);
        QCOMPARE(logged(QStringLiteral("session/resume")).last().value(QStringLiteral("params")).toObject()
                     .value(QStringLiteral("sessionId")).toString(), ids.at(2));
        for (int i : {0, 1, 3, 4}) {
            QVERIFY(w2->tabRestoring(i));
            QVERIFY(!w2->tabClient(i)->isConnected());
            QVERIFY(w2->tabClient(i)->sessionId().isEmpty());
            QVERIFY(!w2->tabClient(i)->findChild<QProcess *>());
            QCOMPARE(w2->tabStatus(i), QStringLiteral("off"));
        }
        // Closing a never-activated restored tab must not spawn its client.
        QVERIFY(w2->closeTab(4));
        QCOMPARE(w2->tabCount(), 4);
        QTest::qWait(100);
        QCOMPARE(logged(QStringLiteral("initialize")).size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(QSettings().value(QStringLiteral("tabs/open")).toStringList(),
                                  ids.mid(0, 4), 5000);
        QCOMPARE(w2->activeTabIndex(), 2);

        // First selection spawns + resumes that restored tab.
        w2->activateTab(0);
        QVERIFY(waitTabReady(w2.data(), 0));
        QCOMPARE(w2->tabClient(0)->sessionId(), ids.at(0));
        QCOMPARE(w2->tabTitle(0), QStringLiteral("Tab 0"));
        QVERIFY(!w2->tabRestoring(0));
        QVERIFY(w2->tabClient(0)->isConnected());
        QCOMPARE(logged(QStringLiteral("initialize")).size(), 2);

        // Switching back to an already-restored tab spawns nothing new.
        w2->activateTab(2);
        QVERIFY(waitTabReady(w2.data(), 2));
        QCOMPARE(w2->tabClient(2)->sessionId(), ids.at(2));
        QTest::qWait(150);
        QCOMPARE(logged(QStringLiteral("initialize")).size(), 2);

        // Another lazy restored tab restores on its first activation.
        w2->activateTab(3);
        QVERIFY(waitTabReady(w2.data(), 3));
        QCOMPARE(w2->tabClient(3)->sessionId(), ids.at(3));
        QCOMPARE(w2->tabTitle(3), QStringLiteral("Tab 3"));
        QCOMPARE(logged(QStringLiteral("initialize")).size(), 3);
        QVERIFY(w2->tabRestoring(1));

        // A brand-new tab still spawns immediately.
        QVERIFY(w2->newTab());
        const int fresh = w2->activeTabIndex();
        QVERIFY(waitTabReady(w2.data(), fresh));
        QCOMPARE(logged(QStringLiteral("initialize")).size(), 4);
        QVERIFY(!w2->tabRestoring(fresh));
    }

    // #174: a remote profile made active in Settings without reconnecting,
    // then "Switch Hermes connection to This machine": the live local client
    // must be reused, never launched over (which used to fail with
    // "Couldn't start Hermes.").
    void switchToLocalWithLiveLocalConnectionStaysReady() {
        struct Reset { ~Reset() { HostManager::clearAll(); } } reset;
        HostManager::clearAll();
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
        const QString remoteId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        QVERIFY(!remoteId.isEmpty());
        QVERIFY(HostManager::setActiveId(remoteId));
        // The picker's switch action sets active back to local and reconnects.
        QVERIFY(HostManager::setActiveId(QLatin1String(HostManager::localId())));
        w->connectToHermes();
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
        QVERIFY(w->client()->isConnected());
        QVERIFY(w->client()->isReady());
        QVERIFY(!w->client()->isRemote());
        QVERIFY(!chatText(w.data()).contains(QStringLiteral("Couldn't start Hermes")));
        QVERIFY(w->chat()->bannerTitle() != QStringLiteral("Hermes isn't running"));
    }

    void workspacePickerSwitchToLocalClosesAndStaysReady() {
        struct Reset { ~Reset() { HostManager::clearAll(); } } reset;
        HostManager::clearAll();
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
        const QString remoteId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        QVERIFY(!remoteId.isEmpty());
        QVERIFY(HostManager::setActiveId(remoteId));
        const QString work = m_dir.filePath(QStringLiteral("switch-local-work"));
        QVERIFY(QDir().mkpath(work));

        bool clicked = false;
        QTimer driver;
        driver.setInterval(50);
        QObject::connect(&driver, &QTimer::timeout, &driver, [&]() {
            for (QWidget *top : QApplication::topLevelWidgets()) {
                auto *picker = qobject_cast<WorkspacePicker *>(top);
                if (!picker || !picker->isVisible()) continue;
                picker->selectLocationById(QStringLiteral("place:Home"));
                if (!picker->goToPath(work)) return;
                picker->chooseCurrent();   // incompatible: offers the switch action
                if (!picker->isVisible() || !picker->switchButton()->isVisible()) return;
                picker->switchButton()->click();
                clicked = true;
                driver.stop();
                return;
            }
        });
        driver.start();
        w->openWorkspacePicker();
        driver.stop();
        QVERIFY(clicked);
        QCOMPARE(HostManager::activeId(), QString::fromLatin1(HostManager::localId()));
        QCOMPARE(QSettings().value(QStringLiteral("session/workspace")).toString(), work);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
        QVERIFY(w->client()->isConnected() && w->client()->isReady());
        QVERIFY(!w->client()->isRemote());
        QVERIFY(!chatText(w.data()).contains(QStringLiteral("Couldn't start Hermes")));
        QVERIFY(w->chat()->bannerTitle() != QStringLiteral("Hermes isn't running"));
        QVERIFY(!w->findChild<WorkspacePicker *>());
    }

    // #174: a real remote transport (fake `ssh` running the scripted ACP agent)
    // is stopped and cleared when switching back to this machine, and the local
    // agent launches cleanly to Ready.
    void remoteConnectionSwitchToLocalRestartsCleanly() {
        const QByteArray oldPath = qgetenv("PATH");
        const QString sshLog = m_dir.filePath(QStringLiteral("fake-ssh.log"));
        const QString bin = m_dir.filePath(QStringLiteral("fakessh-bin"));
        QVERIFY(QDir().mkpath(bin));
        writeExecutable(bin + QStringLiteral("/ssh"),
            QStringLiteral("#!/bin/sh\n"
                           "echo \"$@\" >> '%1'\n"
                           "while [ $# -gt 0 ] && [ \"$1\" != \"--\" ]; do shift; done\n"
                           "[ $# -gt 0 ] && shift\n"
                           "dest=\"$1\"; [ $# -gt 0 ] && shift\n"
                           "last=\"\"; for a in \"$@\"; do last=\"$a\"; done\n"
                           "if [ \"$last\" = \"acp\" ]; then\n"
                           "  exe=\"$1\"; shift\n"
                           "  exec \"$exe\" \"$@\"\n"
                           "fi\n"
                           "printf 'PATH=%s\\nVER=0.23.3\\n' '%2'\n").arg(sshLog, m_wrapper));
        struct Reset {
            QByteArray path;
            ~Reset() { qputenv("PATH", path); HostManager::clearAll(); }
        } reset{oldPath};
        HostManager::clearAll();
        qputenv("PATH", (bin + QLatin1Char(':') + QString::fromLocal8Bit(oldPath)).toUtf8());
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 10000);
        const QString remoteId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        QVERIFY(!remoteId.isEmpty());
        QVERIFY(HostManager::setActiveId(remoteId));
        w->connectToHermes();
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isRemote(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isConnected() && w->client()->isReady(), 15000);
        QCOMPARE(w->client()->remoteHost(), QStringLiteral("deploy@box"));
        QString logText;
        {
            QFile f(sshLog);
            if (f.open(QIODevice::ReadOnly)) logText = QString::fromUtf8(f.readAll());
        }
        QVERIFY2(logText.contains(QStringLiteral("deploy@box")), qPrintable(logText));

        QVERIFY(HostManager::setActiveId(QLatin1String(HostManager::localId())));
        w->connectToHermes();
        QTRY_VERIFY_WITH_TIMEOUT(!w->client()->isRemote(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isConnected() && w->client()->isReady(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(w->stateText().startsWith(QStringLiteral("Ready")), 5000);
        QVERIFY(w->client()->remoteHost().isEmpty());
        QVERIFY(!chatText(w.data()).contains(QStringLiteral("Couldn't start Hermes")));
        QVERIFY(w->chat()->bannerTitle() != QStringLiteral("Hermes isn't running"));
    }

    // #177: Settings uses a staged draft. Cancel (button) discards edits across
    // Appearance, Agent and Connection, reverts live previews and writes nothing
    // to QSettings, Hermes config or ConfigHistory.
    void settingsCancelDiscardsStagedDraftAndWritesNothing() {
        SettingsTestState state;
        const QString hermesHome = QString::fromLocal8Bit(qgetenv("HERMES_HOME"));
        const int baseCount = seedSettingsBaseline(hermesHome, state.hermesCfg);
        QVERIFY(baseCount >= 1);
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.show();
        QTRY_VERIFY_WITH_TIMEOUT(dlg.isVisible(), 3000);

        auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
        auto *light = dlg.findChild<QPushButton *>(QStringLiteral("theme-light"));
        auto *scale = dlg.findChild<QSlider *>(QStringLiteral("interfaceScale"));
        auto *scaleLabel = dlg.findChild<QLabel *>(QStringLiteral("interfaceScaleLabel"));
        auto *chatSpin = dlg.findChild<QSpinBox *>(QStringLiteral("chatPxSpin"));
        auto *spell = dlg.findChild<QCheckBox *>(QStringLiteral("spellCheckToggle"));
        auto *save = dlg.findChild<QPushButton *>(QStringLiteral("settingsSave"));
        auto *cancel = dlg.findChild<QPushButton *>(QStringLiteral("settingsCancel"));
        auto *dirty = dlg.findChild<QLabel *>(QStringLiteral("settingsDirtyLabel"));
        QVERIFY(dark && light && scale && scaleLabel && chatSpin && spell && save && cancel && dirty);

        QVERIFY(light->isChecked());
        QVERIFY(!dark->isChecked());
        QVERIFY(!save->isEnabled());
        QVERIFY(!dlg.isDirty());
        QVERIFY(dirty->text().contains(QStringLiteral("No unsaved changes")));
        QVERIFY(!save->accessibleName().isEmpty());
        QVERIFY(!save->toolTip().isEmpty());
        QVERIFY(!cancel->accessibleName().isEmpty());
        QVERIFY(!cancel->toolTip().isEmpty());

        const QVariantMap settingsBefore = settingsSnapshot();
        const QByteArray hermesBefore = readAllBytes(state.hermesCfg);
        const int histBefore = ConfigHistory::instance().history().size();

        // Stage changes across panels.
        dark->click();
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
        QVERIFY(dark->isChecked());
        scale->setValue(125);
        scale->sliderReleased();
        QCOMPARE(scaleLabel->text(), QStringLiteral("125%"));
        QVERIFY(qFuzzyCompare(Theme::instance().scale(), 1.25));
        chatSpin->setValue(20);
        QCOMPARE(fonts.chatPx(), 20);
        QVERIFY(spell->isChecked());
        spell->click();
        QVERIFY(!spell->isChecked());

        dlg.showPage(QStringLiteral("agent"));
        QTest::qWait(30);
        QLineEdit *override = nullptr;
        for (QLineEdit *e : dlg.findChildren<QLineEdit *>())
            if (e->accessibleName() == QStringLiteral("Hermes executable override")) override = e;
        QVERIFY(override);
        override->setText(QStringLiteral("/tmp/custom-hermes"));
        emit override->editingFinished();

        dlg.showPage(QStringLiteral("connection"));
        QComboBox *hostCombo = nullptr;
        for (QComboBox *c : dlg.findChildren<QComboBox *>())
            if (c->accessibleName() == QStringLiteral("Host")) hostCombo = c;
        QLineEdit *destination = nullptr;
        for (QLineEdit *e : dlg.findChildren<QLineEdit *>())
            if (e->accessibleName() == QStringLiteral("SSH destination")) destination = e;
        QVERIFY(hostCombo && destination);
        const int hostIdx = hostCombo->findData(QStringLiteral("host01"));
        QVERIFY(hostIdx >= 0);
        hostCombo->setCurrentIndex(hostIdx);
        QCoreApplication::processEvents();
        QCOMPARE(destination->text(), QStringLiteral("alice@example"));
        destination->setText(QStringLiteral("bob@example"));
        destination->setFocus();

        QVERIFY(dlg.isDirty());
        QVERIFY(save->isEnabled());
        QVERIFY(dirty->text().contains(QStringLiteral("Unsaved")));
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
        QVERIFY(qFuzzyCompare(Theme::instance().scale(), 1.25));
        QCOMPARE(fonts.chatPx(), 20);
        // Nothing persisted yet.
        QCOMPARE(QSettings().value(QStringLiteral("appearance/theme")).toString(), QStringLiteral("light"));
        QCOMPARE(QSettings().value(QStringLiteral("appearance/scale")).toDouble(), 1.0);
        QCOMPARE(QSettings().value(QStringLiteral("fonts/chat")).toInt(), 18);
        QCOMPARE(QSettings().value(QStringLiteral("spellcheck/enabled")).toBool(), true);
        QVERIFY(QSettings().value(QStringLiteral("hermes/executable")).toString().isEmpty());
        QCOMPARE(HostManager::activeId(), QStringLiteral("local"));
        QCOMPARE(HostManager::profile(QStringLiteral("host01")).destination, QStringLiteral("alice@example"));

        // Cancel asks first when dirty; Keep Editing (false) leaves it open.
        int asked = 0;
        SettingsDialog::setDiscardConfirmHandler([&](QWidget *) { ++asked; return false; });
        dlg.reject();
        QCOMPARE(asked, 1);
        QVERIFY(dlg.isVisible());
        QVERIFY(dlg.isDirty());
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);

        // Discard (true) reverts controls and live appearance, writes nothing.
        SettingsDialog::setDiscardConfirmHandler([&](QWidget *) { ++asked; return true; });
        cancel->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);
        QCOMPARE(asked, 2);
        QVERIFY(light->isChecked() && !dark->isChecked());
        QCOMPARE(scale->value(), 100);
        QCOMPARE(scaleLabel->text(), QStringLiteral("100%"));
        QCOMPARE(chatSpin->value(), 18);
        QVERIFY(spell->isChecked());
        QCOMPARE(override->text(), QString());
        QCOMPARE(hostCombo->currentData().toString(), QStringLiteral("local"));
        QVERIFY(!destination->isEnabled());
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Light);
        QVERIFY(qFuzzyCompare(Theme::instance().scale(), 1.0));
        QCOMPARE(fonts.chatPx(), 18);
        QVERIFY(!dlg.isDirty());
        QVERIFY(!save->isEnabled());
        QCOMPARE(settingsSnapshot(), settingsBefore);
        QCOMPARE(readAllBytes(state.hermesCfg), hermesBefore);
        QCOMPARE(ConfigHistory::instance().history().size(), histBefore);
        SettingsDialog::setDiscardConfirmHandler({});
    }

    // #177: Esc and closing via X behave like Cancel (confirm when dirty,
    // revert live previews, write nothing).
    void settingsEscAndCloseDiscardStagedDraft() {
        SettingsTestState state;
        const QString hermesHome = QString::fromLocal8Bit(qgetenv("HERMES_HOME"));
        const int baseCount = seedSettingsBaseline(hermesHome, state.hermesCfg);
        const QVariantMap settingsBefore = settingsSnapshot();
        const QByteArray hermesBefore = readAllBytes(state.hermesCfg);
        FontSettings fonts;

        {
            SettingsDialog dlg(nullptr, &fonts);
            dlg.show();
            QTRY_VERIFY_WITH_TIMEOUT(dlg.isVisible(), 3000);
            auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
            auto *light = dlg.findChild<QPushButton *>(QStringLiteral("theme-light"));
            QVERIFY(dark && light);
            dark->click();
            QVERIFY(dark->isChecked());
            QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
            int asked = 0;
            SettingsDialog::setDiscardConfirmHandler([&](QWidget *) { ++asked; return false; });
            QTest::keyClick(&dlg, Qt::Key_Escape);
            QCOMPARE(asked, 1);
            QVERIFY(dlg.isVisible());
            QVERIFY(dlg.isDirty());
            QVERIFY(dark->isChecked());
            SettingsDialog::setDiscardConfirmHandler([&](QWidget *) { ++asked; return true; });
            QTest::keyClick(&dlg, Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);
            QCOMPARE(asked, 2);
            QVERIFY(light->isChecked() && !dark->isChecked());
            QCOMPARE(Theme::instance().mode(), Theme::Mode::Light);
            QVERIFY(!dlg.isDirty());
            QCOMPARE(settingsSnapshot(), settingsBefore);
            QCOMPARE(readAllBytes(state.hermesCfg), hermesBefore);
            QCOMPARE(ConfigHistory::instance().history().size(), baseCount);
        }

        {
            SettingsDialog dlg(nullptr, &fonts);
            dlg.show();
            QTRY_VERIFY_WITH_TIMEOUT(dlg.isVisible(), 3000);
            auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
            auto *light = dlg.findChild<QPushButton *>(QStringLiteral("theme-light"));
            QVERIFY(dark && light);
            dark->click();
            QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
            int asked = 0;
            SettingsDialog::setDiscardConfirmHandler([&](QWidget *) { ++asked; return false; });
            QVERIFY(!dlg.close());
            QCOMPARE(asked, 1);
            QVERIFY(dlg.isVisible());
            QVERIFY(dark->isChecked());
            SettingsDialog::setDiscardConfirmHandler([&](QWidget *) { ++asked; return true; });
            QVERIFY(dlg.close());
            QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);
            QCOMPARE(asked, 2);
            QVERIFY(light->isChecked() && !dark->isChecked());
            QCOMPARE(Theme::instance().mode(), Theme::Mode::Light);
            QCOMPARE(settingsSnapshot(), settingsBefore);
            QCOMPARE(readAllBytes(state.hermesCfg), hermesBefore);
            QCOMPARE(ConfigHistory::instance().history().size(), baseCount);
        }
        SettingsDialog::setDiscardConfirmHandler({});
    }

    // #177: Save persists a multi-panel staged draft in one config-history
    // commit, and the values survive opening a fresh dialog / new objects.
    void settingsSaveAppliesBatchPersistsAndCommitsOnce() {
        SettingsTestState state;
        const QString hermesHome = QString::fromLocal8Bit(qgetenv("HERMES_HOME"));
        const int baseCount = seedSettingsBaseline(hermesHome, state.hermesCfg);
        const QVariantMap settingsBefore = settingsSnapshot();
        FontSettings fonts;
        {
            SettingsDialog dlg(nullptr, &fonts);
            dlg.show();
            QTRY_VERIFY_WITH_TIMEOUT(dlg.isVisible(), 3000);
            auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
            auto *scale = dlg.findChild<QSlider *>(QStringLiteral("interfaceScale"));
            auto *scaleLabel = dlg.findChild<QLabel *>(QStringLiteral("interfaceScaleLabel"));
            auto *chatSpin = dlg.findChild<QSpinBox *>(QStringLiteral("chatPxSpin"));
            auto *thinkSpin = dlg.findChild<QSpinBox *>(QStringLiteral("thinkingPxSpin"));
            auto *toolSpin = dlg.findChild<QSpinBox *>(QStringLiteral("toolPxSpin"));
            auto *spell = dlg.findChild<QCheckBox *>(QStringLiteral("spellCheckToggle"));
            auto *autoRestart = dlg.findChild<QCheckBox *>(QStringLiteral("autoRestartCheck"));
            auto *save = dlg.findChild<QPushButton *>(QStringLiteral("settingsSave"));
            QVERIFY(dark && scale && scaleLabel && chatSpin && thinkSpin && toolSpin && spell && autoRestart && save);
            QVERIFY(!save->isEnabled());
            dark->click();
            scale->setValue(130);
            scale->sliderReleased();
            chatSpin->setValue(21);
            thinkSpin->setValue(17);
            toolSpin->setValue(15);
            spell->click();

            dlg.showPage(QStringLiteral("agent"));
            QTest::qWait(30);
            QLineEdit *override = nullptr;
            for (QLineEdit *e : dlg.findChildren<QLineEdit *>())
                if (e->accessibleName() == QStringLiteral("Hermes executable override")) override = e;
            QVERIFY(override);
            override->setText(QStringLiteral("/opt/hermes/bin/hermes"));
            emit override->editingFinished();
            QVERIFY(autoRestart->isChecked());
            autoRestart->click();
            QVERIFY(!autoRestart->isChecked());

            dlg.showPage(QStringLiteral("connection"));
            QComboBox *hostCombo = nullptr;
            for (QComboBox *c : dlg.findChildren<QComboBox *>())
                if (c->accessibleName() == QStringLiteral("Host")) hostCombo = c;
            QLineEdit *destination = nullptr, *options = nullptr, *launcher = nullptr;
            for (QLineEdit *e : dlg.findChildren<QLineEdit *>()) {
                if (e->accessibleName() == QStringLiteral("SSH destination")) destination = e;
                if (e->accessibleName() == QStringLiteral("Extra ssh options")) options = e;
                if (e->accessibleName() == QStringLiteral("Remote launcher")) launcher = e;
            }
            QVERIFY(hostCombo && destination && options && launcher);
            const int hostIdx = hostCombo->findData(QStringLiteral("host01"));
            QVERIFY(hostIdx >= 0);
            hostCombo->setCurrentIndex(hostIdx);
            QCoreApplication::processEvents();
            QCOMPARE(destination->text(), QStringLiteral("alice@example"));
            destination->setText(QStringLiteral("bob@example"));
            options->setText(QStringLiteral("-p 2222"));
            launcher->setText(QStringLiteral("hermes2"));

            QVERIFY(dlg.isDirty());
            QVERIFY(save->isEnabled());
            // No commit until Save.
            QCOMPARE(ConfigHistory::instance().history().size(), baseCount);
            save->click();
            QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);
        }

        QVERIFY(settingsSnapshot() != settingsBefore);
        const auto commits = ConfigHistory::instance().history();
        QCOMPARE(commits.size(), baseCount + 1);
        QVERIFY2(commits.first().message.contains(QStringLiteral("Consiglio settings saved")),
                 qPrintable(commits.first().message));
        QVERIFY(commits.first().message.contains(QStringLiteral("appearance/theme")));
        QVERIFY(commits.first().message.contains(QStringLiteral("appearance/scale")));
        QVERIFY(commits.first().message.contains(QStringLiteral("fonts/chat")));
        QVERIFY(commits.first().message.contains(QStringLiteral("spellcheck/enabled")));
        QVERIFY(commits.first().message.contains(QStringLiteral("hermes/executable")));
        QVERIFY(commits.first().message.contains(QStringLiteral("hosts")));
        QVERIFY(commits.first().files.contains(QStringLiteral("consiglio/Consiglio.ini")));

        QSettings s;
        QCOMPARE(s.value(QStringLiteral("appearance/theme")).toString(), QStringLiteral("dark"));
        QVERIFY(qAbs(s.value(QStringLiteral("appearance/scale")).toDouble() - 1.3) < 1e-6);
        QCOMPARE(s.value(QStringLiteral("fonts/chat")).toInt(), 21);
        QCOMPARE(s.value(QStringLiteral("fonts/thinking")).toInt(), 17);
        QCOMPARE(s.value(QStringLiteral("fonts/tool")).toInt(), 15);
        QCOMPARE(s.value(QStringLiteral("spellcheck/enabled")).toBool(), false);
        QCOMPARE(s.value(QStringLiteral("hermes/executable")).toString(), QStringLiteral("/opt/hermes/bin/hermes"));
        QCOMPARE(s.value(QStringLiteral("hermes/autoRestart")).toBool(), false);
        QCOMPARE(HostManager::activeId(), QStringLiteral("host01"));
        QCOMPARE(HostManager::profile(QStringLiteral("host01")).destination, QStringLiteral("bob@example"));
        QCOMPARE(HostManager::profile(QStringLiteral("host01")).options, QStringLiteral("-p 2222"));
        QCOMPARE(HostManager::profile(QStringLiteral("host01")).launcher, QStringLiteral("hermes2"));
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
        QVERIFY(qFuzzyCompare(Theme::instance().scale(), 1.3));
        QCOMPARE(fonts.chatPx(), 21);
        QCOMPARE(fonts.thinkingPx(), 17);
        QCOMPARE(fonts.toolPx(), 15);

        // Reopen / restart persistence: new FontSettings, SpellChecker and dialog
        // read the saved values back.
        FontSettings fonts2;
        QCOMPARE(fonts2.chatPx(), 21);
        QCOMPARE(fonts2.thinkingPx(), 17);
        QCOMPARE(fonts2.toolPx(), 15);
        SpellChecker checker;
        QCOMPARE(checker.isEnabled(), false);
        SettingsDialog reopened(nullptr, &fonts2);
        auto *dark2 = reopened.findChild<QPushButton *>(QStringLiteral("theme-dark"));
        auto *scale2 = reopened.findChild<QSlider *>(QStringLiteral("interfaceScale"));
        auto *scaleLabel2 = reopened.findChild<QLabel *>(QStringLiteral("interfaceScaleLabel"));
        auto *chat2 = reopened.findChild<QSpinBox *>(QStringLiteral("chatPxSpin"));
        auto *spell2 = reopened.findChild<QCheckBox *>(QStringLiteral("spellCheckToggle"));
        auto *autoRestart2 = reopened.findChild<QCheckBox *>(QStringLiteral("autoRestartCheck"));
        auto *save2 = reopened.findChild<QPushButton *>(QStringLiteral("settingsSave"));
        QVERIFY(dark2 && scale2 && scaleLabel2 && chat2 && spell2 && autoRestart2 && save2);
        QVERIFY(dark2->isChecked());
        QCOMPARE(scale2->value(), 130);
        QCOMPARE(scaleLabel2->text(), QStringLiteral("130%"));
        QCOMPARE(chat2->value(), 21);
        QVERIFY(!spell2->isChecked());
        QVERIFY(!autoRestart2->isChecked());
        QLineEdit *override2 = nullptr;
        for (QLineEdit *e : reopened.findChildren<QLineEdit *>())
            if (e->accessibleName() == QStringLiteral("Hermes executable override")) override2 = e;
        QVERIFY(override2);
        QCOMPARE(override2->text(), QStringLiteral("/opt/hermes/bin/hermes"));
        QComboBox *host2 = nullptr;
        for (QComboBox *c : reopened.findChildren<QComboBox *>())
            if (c->accessibleName() == QStringLiteral("Host")) host2 = c;
        QVERIFY(host2);
        QCOMPARE(host2->currentData().toString(), QStringLiteral("host01"));
        QLineEdit *dest2 = nullptr;
        for (QLineEdit *e : reopened.findChildren<QLineEdit *>())
            if (e->accessibleName() == QStringLiteral("SSH destination")) dest2 = e;
        QVERIFY(dest2);
        QCOMPARE(dest2->text(), QStringLiteral("bob@example"));
        QVERIFY(!reopened.isDirty());
        QVERIFY(!save2->isEnabled());
        reopened.show();
        QTRY_VERIFY_WITH_TIMEOUT(reopened.isVisible(), 3000);
        SettingsDialog::setDiscardConfirmHandler([](QWidget *) { return true; });
        reopened.close();
        SettingsDialog::setDiscardConfirmHandler({});
    }

    // #177: page action buttons stay immediate while the draft is dirty; Cancel
    // only reverts the staged draft and never removes an action's own commit.
    void settingsPageActionsStayImmediateWhileDraftIsDirty() {
        SettingsTestState state;
        const QString hermesHome = QString::fromLocal8Bit(qgetenv("HERMES_HOME"));
        const int baseCount = seedSettingsBaseline(hermesHome, state.hermesCfg);
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        dlg.show();
        QTRY_VERIFY_WITH_TIMEOUT(dlg.isVisible(), 3000);
        auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
        auto *light = dlg.findChild<QPushButton *>(QStringLiteral("theme-light"));
        QVERIFY(dark && light);
        dark->click();
        QVERIFY(dlg.isDirty());
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
        const QVariantMap settingsBefore = settingsSnapshot();

        // External drift so the manual snapshot action has something to commit.
        {
            QFile cfg(state.hermesCfg);
            QVERIFY(cfg.open(QIODevice::WriteOnly | QIODevice::Append));
            cfg.write("# action change\n");
        }
        dlg.showPage(QStringLiteral("confighistory"));
        dlg.refreshConfigHistory();
        auto *snapshotBtn = dlg.findChild<QPushButton *>(QStringLiteral("configHistorySnapshot"));
        QVERIFY(snapshotBtn);
        snapshotBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(ConfigHistory::instance().history().size() == baseCount + 1, 5000);
        QVERIFY(ConfigHistory::instance().history().first().message.contains(QStringLiteral("Manual snapshot")));
        QVERIFY(dlg.isDirty());
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Dark);
        QCOMPARE(settingsSnapshot(), settingsBefore);

        SettingsDialog::setDiscardConfirmHandler([](QWidget *) { return true; });
        dlg.reject();
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);
        QVERIFY(light->isChecked() && !dark->isChecked());
        QCOMPARE(Theme::instance().mode(), Theme::Mode::Light);
        QCOMPARE(ConfigHistory::instance().history().size(), baseCount + 1);
        QCOMPARE(settingsSnapshot(), settingsBefore);
        SettingsDialog::setDiscardConfirmHandler({});
    }

    // #177: Settings persistence stays inside the isolated sandbox paths
    // (QSettings + config-history repo under XDG, Hermes config under HERMES_HOME).
    void settingsSaveStaysInsideIsolatedSandbox() {
        SettingsTestState state;
        const QString hermesHome = QString::fromLocal8Bit(qgetenv("HERMES_HOME"));
        const int baseCount = seedSettingsBaseline(hermesHome, state.hermesCfg);
        FontSettings fonts;
        SettingsDialog dlg(nullptr, &fonts);
        auto *dark = dlg.findChild<QPushButton *>(QStringLiteral("theme-dark"));
        auto *save = dlg.findChild<QPushButton *>(QStringLiteral("settingsSave"));
        QVERIFY(dark && save);
        dark->click();
        QVERIFY(save->isEnabled());
        save->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dlg.isVisible(), 3000);

        const QString xdg = m_dir.filePath(QStringLiteral("config"));
        const QString qsPath = QSettings().fileName();
#if defined(Q_OS_MACOS) || defined(Q_OS_MAC)
        // Native macOS QSettings uses ~/Library/Preferences/*.plist (XDG is
        // only honoured for the IniFormat used by --sandbox).
        QVERIFY2(qsPath.contains(QStringLiteral("ConsiglioMainWindowTest")), qPrintable(qsPath));
        QVERIFY2(ConfigHistory::consiglioSettingsPath() == QDir::cleanPath(qsPath),
                 qPrintable(ConfigHistory::consiglioSettingsPath()));
        QVERIFY2(ConfigHistory::repoDir().startsWith(QFileInfo(qsPath).absolutePath()),
                 qPrintable(ConfigHistory::repoDir()));
#else
        QVERIFY2(qsPath.startsWith(xdg), qPrintable(qsPath));
        QVERIFY2(ConfigHistory::consiglioSettingsPath().startsWith(xdg),
                 qPrintable(ConfigHistory::consiglioSettingsPath()));
        QVERIFY2(ConfigHistory::repoDir().startsWith(xdg), qPrintable(ConfigHistory::repoDir()));
#endif
        QVERIFY2(ConfigHistory::hermesConfigPath().startsWith(m_dir.filePath(QStringLiteral("hermes-home"))),
                 qPrintable(ConfigHistory::hermesConfigPath()));
        QVERIFY(!ConfigHistory::repoDir().startsWith(QDir(QDir::homePath()).filePath(QStringLiteral(".hermes"))));
        QCOMPARE(QSettings().value(QStringLiteral("appearance/theme")).toString(), QStringLiteral("dark"));
        QCOMPARE(ConfigHistory::instance().history().size(), baseCount + 1);
    }

    // Coherence: the front picker is session-only by default, carries an
    // explicit Session scope label, and its power action sets the Hermes
    // default through the same confirm/backup/propagation path.
    void frontPickerSessionOnlyAndSetAsHermesDefault() {
        const QByteArray savedHome = qgetenv("HERMES_HOME"), savedBin = qgetenv("HERMES_BIN");
        const QString hh = m_dir.filePath(QStringLiteral("hh-provider-coherence"));
        QDir().mkpath(hh);
        struct Restore {
            MainWindowTest *t;
            QByteArray home, bin;
            ~Restore() {
                if (home.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", home);
                if (bin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", bin);
                HermesConfig::setConfirmHandler({});
                ProviderState::instance().resetForTest();
                t->writeWrapper();
            }
        } restore{this, savedHome, savedBin};
        qputenv("HERMES_HOME", hh.toUtf8());
        writeWrapper(QStringLiteral("FAKE_ACP_CONFIG_FILE=1 FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        const QString cfg = hh + QStringLiteral("/config.yaml");
        {
            QFile f(cfg);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("model.provider: custom\nmodel.default: fake/model\n"
                    "model.base_url: http://127.0.0.1:9/v1\n");
        }

        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QComboBox *combo = w->configCombo(QStringLiteral("model"));
        QVERIFY2(combo->accessibleName().startsWith(QStringLiteral("Model for this session (this tab):")),
                 qPrintable(combo->accessibleName()));
        QVERIFY2(combo->toolTip().contains(QStringLiteral("this session only")), qPrintable(combo->toolTip()));
        QVERIFY2(combo->toolTip().contains(QStringLiteral("Hermes default:")), qPrintable(combo->toolTip()));
        QVERIFY(combo->toolTip().contains(QStringLiteral("Scope: Model for this session (this tab)")));
        QVERIFY(combo->toolTip().contains(QStringLiteral("config.yaml")));
        int special = -1;
        for (int i = 0; i < combo->count(); ++i)
            if (combo->itemData(i).toString() == QLatin1String("__consiglio_set_as_hermes_default__")) special = i;
        QVERIFY(special >= 0);
        QVERIFY(combo->itemText(special).contains(QStringLiteral("Set as Hermes default for new sessions")));
        const int lefty = combo->findData(QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
        QVERIFY(lefty >= 0);

        // Plain selection changes only this tab's ACP session model; config.yaml
        // is not rewritten.
        const QByteArray cfgBefore = [&]() { QFile f(cfg); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }();
        combo->setCurrentIndex(lefty);
        emit combo->activated(lefty);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                  QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"), 5000);
        {
            QFile f(cfg);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), cfgBefore);
        }
        QVERIFY(ProviderState::instance().sessionModel(w->client()).label().contains(
            QStringLiteral("lefty · DeepSeek-V4.1-Flash-1214")));

        // The explicit action opens the same Hermes-default confirm/backup path
        // and propagates the new default (a new session starts when idle).
        // Give the current session some metrics first; the automatic new session
        // must clear them instead of carrying them into the fresh conversation.
        auto *ctxLabel = w->findChild<QLabel *>(QStringLiteral("statusContext"));
        auto *timerLabel = w->findChild<QLabel *>(QStringLiteral("statusTimer"));
        auto *tokensLabel = w->findChild<QLabel *>(QStringLiteral("statusTokens"));
        QVERIFY(ctxLabel && timerLabel && tokensLabel);
        QMetaObject::invokeMethod(w->client(), "contextUsage", Qt::DirectConnection,
                                  Q_ARG(int, 5000), Q_ARG(int, 10000));
        QMetaObject::invokeMethod(w->client(), "turnCompleted", Qt::DirectConnection,
                                  Q_ARG(QString, QStringLiteral("end_turn")),
                                  Q_ARG(qint64, 100), Q_ARG(qint64, 50));
        QTRY_VERIFY_WITH_TIMEOUT(ctxLabel->isVisible() && ctxLabel->text().contains(QStringLiteral("Context")), 5000);
        QVERIFY(!tokensLabel->text().isEmpty());
        timerLabel->setText(QStringLiteral("0:14"));
        combo = w->configCombo(QStringLiteral("model"));
        const int specialNow = combo->findData(QStringLiteral("__consiglio_set_as_hermes_default__"));
        QVERIFY(specialNow >= 0);
        QList<HermesConfig::Change> shown;
        HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &c, const QString &) {
            shown = c;
            return true;
        });
        QSignalSpy applied(&ProviderState::instance(), &ProviderState::globalDefaultApplied);
        combo->setCurrentIndex(specialNow);
        emit combo->activated(specialNow);
        QTRY_VERIFY_WITH_TIMEOUT(applied.count() >= 1, 15000);
        HermesConfig::setConfirmHandler({});
        QCOMPARE(applied.first().at(0).toString(), QStringLiteral("session-picker"));
        bool sawDefault = false;
        for (const auto &ch : shown) {
            if (ch.key == QLatin1String("model.default")
                && ch.newValue == QLatin1String("DeepSeek-V4.1-Flash-1214")) sawDefault = true;
        }
        QVERIFY2(sawDefault, "Hermes-default confirm did not show model.default");
        QFile out(cfg);
        QVERIFY(out.open(QIODevice::ReadOnly));
        const QByteArray cfgAfter = out.readAll();
        QVERIFY(cfgAfter.contains("model.provider: custom"));
        QVERIFY(cfgAfter.contains("model.default: DeepSeek-V4.1-Flash-1214"));
        QVERIFY(!HermesConfig::backups().isEmpty());
        // Automatic new session started by the global apply: status metrics
        // reset (no stale Context %, duration or token counts from the old chat).
        QTRY_VERIFY_WITH_TIMEOUT(w->client()->isReady(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(ctxLabel->isHidden(), 5000);
        QVERIFY(ctxLabel->text().isEmpty());
        QCOMPARE(timerLabel->text(), QStringLiteral("0:00"));
        QTRY_VERIFY_WITH_TIMEOUT(tokensLabel->text().isEmpty(), 5000);
    }

    // Coherence: each tab keeps its own session model; switching the active tab
    // updates the picker/label and background changes never overwrite it.
    void providerTabsKeepIndependentSessionModels() {
        writeWrapper(QStringLiteral("FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QVERIFY(w->newTab());
        QCOMPARE(w->tabCount(), 2);
        QVERIFY(waitTabReady(w.data(), 1));
        QVERIFY(waitTabReady(w.data(), 0));

        w->activateTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QComboBox *c0 = w->configCombo(QStringLiteral("model"));
        const int lefty = c0->findData(QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
        QVERIFY(lefty >= 0);
        c0->setCurrentIndex(lefty);
        emit c0->activated(lefty);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                  QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(ProviderState::instance().sessionModel(w->tabClient(0)).providerName,
                                  QStringLiteral("lefty"), 5000);

        w->activateTab(1);
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 5000);
        QComboBox *c1 = w->configCombo(QStringLiteral("model"));
        const int godzilla = c1->findData(QStringLiteral("custom:godzilla:Qwen4-35B-A3B-ablate2way"));
        QVERIFY(godzilla >= 0);
        c1->setCurrentIndex(godzilla);
        emit c1->activated(godzilla);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                  QStringLiteral("custom:godzilla:Qwen4-35B-A3B-ablate2way"), 5000);
        QCOMPARE(ProviderState::instance().sessionModel(w->tabClient(0)).providerName, QStringLiteral("lefty"));
        QCOMPARE(ProviderState::instance().sessionModel(w->tabClient(1)).providerName, QStringLiteral("godzilla"));

        // Background tab changes do not overwrite the active tab's picker.
        const QString activeBefore = w->configCombo(QStringLiteral("model"))->currentData().toString();
        const ModelRef target = ProviderState::instance().parseChoice(QStringLiteral("fake/large"),
                                                                      QStringLiteral("Fake Large"));
        QString error;
        QVERIFY2(ProviderState::instance().switchSessionModel(w->tabClient(0), target, &error), qPrintable(error));
        QTest::qWait(250);
        QCOMPARE(w->configCombo(QStringLiteral("model"))->currentData().toString(), activeBefore);
        QCOMPARE(ProviderState::instance().sessionModel(w->tabClient(1)).providerName, QStringLiteral("godzilla"));

        w->activateTab(0);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                  QStringLiteral("fake/large"), 5000);
        w->activateTab(1);
        QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                  QStringLiteral("custom:godzilla:Qwen4-35B-A3B-ablate2way"), 5000);
    }

    // #190: /model's "Make this the Hermes default for new sessions" checkbox
    // persists through Consiglio's confirm/backup/ConfigHistory path (not a
    // Hermes slash command), and unchecked stays session-only.
    void modelDialogPersistDefaultUpdatesConfigAndNewSession() {
        const QByteArray savedHome = qgetenv("HERMES_HOME"), savedBin = qgetenv("HERMES_BIN");
        const QString hh = m_dir.filePath(QStringLiteral("hh-model-global"));
        QDir(hh).removeRecursively();
        QDir().mkpath(hh);
        struct Restore {
            MainWindowTest *t;
            QByteArray home, bin;
            ~Restore() {
                if (home.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", home);
                if (bin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", bin);
                HermesConfig::setConfirmHandler({});
                ProviderState::instance().resetForTest();
                t->writeWrapper();
            }
        } restore{this, savedHome, savedBin};
        qputenv("HERMES_HOME", hh.toUtf8());
        writeWrapper(QStringLiteral("FAKE_ACP_CONFIG_FILE=1 FAKE_ACP_CUSTOM_CHOICES=1 FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        const QString cfg = hh + QStringLiteral("/config.yaml");
        {
            QFile f(cfg);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("model.provider: custom\n"
                    "model.default: fake/model\n"
                    "model.base_url: http://127.0.0.1:9/v1\n"
                    "custom_providers:\n"
                    "  godzilla:\n"
                    "    base_url: http://127.0.0.1:9/v1\n"
                    "  lefty:\n"
                    "    base_url: http://192.168.1.249:8888/v1\n");
        }
        ConfigHistory::instance().ensureInitialized();
        const int historyBefore = ConfigHistory::instance().history().size();
        const QByteArray cfgBefore = readAllBytes(cfg);

        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        // Unchecked: session-only, no config/backup/history writes, no confirm.
        {
            int confirms = 0;
            HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &,
                                                const QString &) { ++confirms; return true; });
            QScopedPointer<QDialog> d(w->createCommandDialog("model"));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(host);
            w->wireCommandDialog(host);
            QVERIFY(host->pickerCount() >= 2);
            host->setSelectedValue(QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
            QVERIFY(!host->persistAsDefault());
            QVERIFY(host->saveButton()->isEnabled());
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTRY_COMPARE_WITH_TIMEOUT(w->configCombo(QStringLiteral("model"))->currentData().toString(),
                                      QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"), 10000);
            QCOMPARE(confirms, 0);
            QCOMPARE(readAllBytes(cfg), cfgBefore);
            QCOMPARE(ConfigHistory::instance().history().size(), historyBefore);
            QVERIFY(HermesConfig::backups().isEmpty());
        }
        // Checked (with the session already on that model): confirm names the
        // three model.* keys, config.yaml updates, backup + history commit are
        // recorded, and the next/new session inherits the new model.
        {
            QList<HermesConfig::Change> shown;
            HermesConfig::setConfirmHandler([&](QWidget *, const QList<HermesConfig::Change> &c,
                                                const QString &) { shown = c; return true; });
            QSignalSpy applied(&ProviderState::instance(), &ProviderState::globalDefaultApplied);
            QScopedPointer<QDialog> d(w->createCommandDialog("model"));
            auto *host = qobject_cast<CommandHostDialog *>(d.data());
            QVERIFY(host);
            w->wireCommandDialog(host);
            QTRY_VERIFY_WITH_TIMEOUT(host->pickerCount() >= 2, 5000);
            host->setSelectedValue(QStringLiteral("custom:lefty:DeepSeek-V4.1-Flash-1214"));
            auto *persist = host->findChild<QCheckBox *>(QStringLiteral("commandPersistDefault"));
            QVERIFY(persist);
            QVERIFY2(persist->text().contains(QStringLiteral("Make this the Hermes default for new sessions")),
                     qPrintable(persist->text()));
            persist->setChecked(true);
            QVERIFY(host->persistAsDefault());
            QVERIFY(host->saveButton()->isEnabled());
            QTest::mouseClick(host->saveButton(), Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(applied.count() >= 1, 15000);
            HermesConfig::setConfirmHandler({});
            QCOMPARE(applied.first().at(0).toString(), QStringLiteral("model-dialog"));
            bool sawProvider = false, sawBase = false, sawDefault = false;
            for (const auto &ch : shown) {
                if (ch.key == QLatin1String("model.provider") && ch.newValue == QLatin1String("custom"))
                    sawProvider = true;
                if (ch.key == QLatin1String("model.base_url")
                    && ch.newValue == QLatin1String("http://192.168.1.249:8888/v1")) sawBase = true;
                if (ch.key == QLatin1String("model.default")
                    && ch.newValue == QLatin1String("DeepSeek-V4.1-Flash-1214")) sawDefault = true;
            }
            QVERIFY2(sawBase && sawDefault, "Hermes-default confirm did not show model.default/model.base_url");
            const QByteArray cfgAfter = readAllBytes(cfg);
            QVERIFY2(cfgAfter.contains("model.provider: custom"), cfgAfter.constData());
            QVERIFY2(cfgAfter.contains("model.base_url: http://192.168.1.249:8888/v1"), cfgAfter.constData());
            QVERIFY2(cfgAfter.contains("model.default: DeepSeek-V4.1-Flash-1214"), cfgAfter.constData());
            QVERIFY(!HermesConfig::backups().isEmpty());
            QVERIFY2(ConfigHistory::instance().history().size() >= historyBefore + 1,
                     "Config Versions did not record the global model change");
            QVERIFY2(ConfigHistory::instance().history().first().message.contains(QStringLiteral("model.default")),
                     qPrintable(ConfigHistory::instance().history().first().message));
            // No /model --global slash command was sent to Hermes.
            bool sentGlobal = false;
            for (const auto &o : logged(QStringLiteral("session/prompt")))
                if (promptText(o).contains(QStringLiteral("--global"))) sentGlobal = true;
            QVERIFY2(!sentGlobal, "the dialog must not rely on Hermes /model --global");
            // The new session inherits the persisted default.
            QTRY_VERIFY_WITH_TIMEOUT(ProviderState::instance().globalDefault().modelId
                                         == QLatin1String("DeepSeek-V4.1-Flash-1214"), 10000);
            QTRY_VERIFY2_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr
                                          && w->configCombo(QStringLiteral("model"))->currentText().contains(
                                              QStringLiteral("DeepSeek-V4.1-Flash-1214")),
                                      qPrintable(w->configCombo(QStringLiteral("model"))
                                                     ? w->configCombo(QStringLiteral("model"))->currentText()
                                                     : QString()),
                                      15000);
        }
    }

    // #193: duplicate model names across custom providers + an alias resolve
    // to unique provider/endpoint-scoped rows with scope/provider tooltips.
    void frontPickerDisambiguatesDuplicateModelsAcrossProvidersAndAliases() {
        const QByteArray savedHome = qgetenv("HERMES_HOME"), savedBin = qgetenv("HERMES_BIN");
        const QString hh = m_dir.filePath(QStringLiteral("hh-duplicate-models"));
        QDir(hh).removeRecursively();
        QDir().mkpath(hh);
        struct Restore {
            MainWindowTest *t;
            QByteArray home, bin;
            ~Restore() {
                if (home.isEmpty()) qunsetenv("HERMES_HOME"); else qputenv("HERMES_HOME", home);
                if (bin.isEmpty()) qunsetenv("HERMES_BIN"); else qputenv("HERMES_BIN", bin);
                ProviderState::instance().resetForTest();
                t->writeWrapper();
            }
        } restore{this, savedHome, savedBin};
        qputenv("HERMES_HOME", hh.toUtf8());
        writeWrapper(QStringLiteral("FAKE_ACP_CONFIG_FILE=1 FAKE_ACP_DUPLICATE_MODELS=1 FAKE_ACP_UNIQUE_SESSIONS=1 "
                                    "FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'"));
        qputenv("HERMES_BIN", m_wrapper.toUtf8());
        const QString cfg = hh + QStringLiteral("/config.yaml");
        {
            QFile f(cfg);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("model.provider: custom\n"
                    "model.default: custom:godzilla-abliterated:Qwen4-35B-A3B-ablate2way\n"
                    "model.base_url: http://192.168.1.243:8084/v1\n"
                    "custom_providers:\n"
                    "  lefty:\n"
                    "    base_url: http://192.168.1.249:8888/v1\n"
                    "  lefty-nothink:\n"
                    "    base_url: http://192.168.1.249:8888/v1\n"
                    "  godzilla-stock:\n"
                    "    base_url: http://192.168.1.243:8083/v1\n"
                    "  godzilla-abliterated:\n"
                    "    base_url: http://192.168.1.243:8084/v1\n"
                    "model_aliases:\n"
                    "  fast: custom:lefty:DeepSeek-V4.1-Flash-1214\n");
        }

        QScopedPointer<MainWindow> w(makeWindow());
        QVERIFY(waitDiscovered(w.data()));
        QTRY_VERIFY_WITH_TIMEOUT(w->configCombo(QStringLiteral("model")) != nullptr, 10000);
        QComboBox *combo = w->configCombo(QStringLiteral("model"));
        QVERIFY(combo);
        QVERIFY2(combo->accessibleName().startsWith(QStringLiteral("Model for this session (this tab):")),
                 qPrintable(combo->accessibleName()));
        QVERIFY2(combo->toolTip().contains(QStringLiteral("this session only")), qPrintable(combo->toolTip()));
        QVERIFY2(combo->toolTip().contains(QStringLiteral("Hermes default:")), qPrintable(combo->toolTip()));

        QSet<QString> seenKeys;
        QStringList labels;
        for (int i = 0; i < combo->count(); ++i) {
            const QString data = combo->itemData(i).toString();
            if (data.isEmpty() || data == QLatin1String("__consiglio_set_as_hermes_default__")) continue;
            QVERIFY2(!seenKeys.contains(data), qPrintable(QStringLiteral("duplicate row for %1").arg(data)));
            seenKeys.insert(data);
            const QString label = combo->itemText(i);
            labels << label;
            const QString tip = combo->itemData(i, Qt::ToolTipRole).toString();
            QVERIFY2(tip.contains(QStringLiteral("Scope: Model for this session (this tab)")), qPrintable(tip));
            QVERIFY2(tip.contains(QStringLiteral("Endpoint:")), qPrintable(tip));
            QVERIFY2(tip.contains(QStringLiteral("Provider:")), qPrintable(tip));
        }
        // Alias `fast` resolves to lefty's DeepSeek and dedupes away.
        QCOMPARE(combo->findData(QStringLiteral("fast")), -1);
        QCOMPARE(seenKeys.size(), 4);
        bool sawLefty = false, sawLeftyNothink = false, sawStock = false, sawAbliterated = false;
        for (const QString &l : labels) {
            if (l.contains(QStringLiteral("lefty · DeepSeek-V4.1-Flash-1214"))
                && l.contains(QStringLiteral("192.168.1.249:8888"))) sawLefty = true;
            if (l.contains(QStringLiteral("lefty-nothink · DeepSeek-V4.1-Flash-1214"))
                && l.contains(QStringLiteral("192.168.1.249:8888"))) sawLeftyNothink = true;
            if (l.contains(QStringLiteral("godzilla-stock · Qwen4-35B-A3B-ablate2way"))
                && l.contains(QStringLiteral("192.168.1.243:8083"))) sawStock = true;
            if (l.contains(QStringLiteral("godzilla-abliterated · Qwen4-35B-A3B-ablate2way"))
                && l.contains(QStringLiteral("192.168.1.243:8084"))) sawAbliterated = true;
        }
        QVERIFY2(sawLefty && sawLeftyNothink && sawStock && sawAbliterated,
                 qPrintable(labels.join(QStringLiteral(" | "))));
    }

    // #192: Settings fits 720x480 and 640x480 screens (and high zoom) with the
    // scrollable body and a sticky Save/Cancel footer fully inside the dialog.
    void settingsDialogFitsSmallScreensWithStickyFooter() {
        const double oldScale = Theme::instance().scale();
        FontSettings fonts;
        auto checkSize = [&](const QSize &size, double scale) {
            Theme::instance().setScale(scale);
            SettingsDialog dlg(nullptr, &fonts);
            dlg.resize(size);
            dlg.show();
            dlg.showPage(QStringLiteral("appearance"));
            QTest::qWait(100);
            QCoreApplication::processEvents();
            QVERIFY2(dlg.width() <= size.width(), qPrintable(QStringLiteral("dialog width %1 > %2")
                                                                 .arg(dlg.width()).arg(size.width())));
            QVERIFY2(dlg.height() <= size.height(), qPrintable(QStringLiteral("dialog height %1 > %2")
                                                                   .arg(dlg.height()).arg(size.height())));
            auto *footer = dlg.findChild<QWidget *>(QStringLiteral("settingsFooter"));
            auto *save = dlg.findChild<QPushButton *>(QStringLiteral("settingsSave"));
            auto *cancel = dlg.findChild<QPushButton *>(QStringLiteral("settingsCancel"));
            QVERIFY(footer && save && cancel);
            QVERIFY(footer->isVisible());
            QVERIFY(save->isVisible());
            QVERIFY(cancel->isVisible());
            for (QWidget *w : {static_cast<QWidget *>(save), static_cast<QWidget *>(cancel)}) {
                const QPoint topLeft = w->mapTo(&dlg, QPoint(0, 0));
                const QRect r(topLeft, w->size());
                QVERIFY2(r.left() >= 0 && r.right() < dlg.width(), "footer button clipped horizontally");
                QVERIFY2(r.top() >= 0 && r.bottom() < dlg.height(), "footer button clipped vertically");
            }
            const QPoint ftl = footer->mapTo(&dlg, QPoint(0, 0));
            QVERIFY(ftl.y() + footer->height() <= dlg.height());
            // The body pages are scrollable and do not overlap the footer.
            QList<QScrollArea *> scrolls = dlg.findChildren<QScrollArea *>();
            QVERIFY(!scrolls.isEmpty());
            for (QScrollArea *s : scrolls) {
                if (!s->isVisible()) continue;
                const QPoint stl = s->mapTo(&dlg, QPoint(0, 0));
                QVERIFY2(stl.y() + s->height() <= ftl.y() + 1, "page content overlaps the sticky footer");
            }
            dlg.close();
            QTest::qWait(30);
        };
        checkSize(QSize(720, 480), 1.0);
        checkSize(QSize(640, 480), 1.0);
        checkSize(QSize(720, 480), 1.5);
        Theme::instance().setScale(oldScale);
    }
};

QTEST_MAIN(MainWindowTest)
#include "test_mainwindow.moc"
