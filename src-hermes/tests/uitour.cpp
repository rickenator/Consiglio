// Offscreen screenshot tour of Consiglio · Hermes.
//
//   QT_QPA_PLATFORM=offscreen ./uitour --out DIR [--theme light|dark] [--real]
//
// Default: drives the scripted fake agent (tests/fake_hermes_acp.py) through
// every UI state. --real uses the `hermes` on PATH (a real model turn needs a
// configured provider). Screenshots are written as DIR/<theme>-NN-name.png.
#include "chatpane.h"
#include "commanddialog.h"
#include "commandui.h"
#include "confighistory.h"
#include "mainwindow.h"
#include "settingsdialog.h"
#include "theme.h"
#include "workspacepicker.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QToolBar>
#include <QToolButton>
#include <functional>

static QString g_out;
static QString g_prefix;
static int g_n = 0;
static QSize g_size(1280, 820);
static QTextStream g_log(stdout);
static QString g_mediaPng;
static QString g_mediaMp4;

static bool waitFor(const std::function<bool()> &pred, int ms) {
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms) return false;
        QTest::qWait(30);
    }
    return true;
}

static void settle(int ms = 250) { QTest::qWait(ms); }

static QString path(const QString &name) {
    return QStringLiteral("%1/%2-%3-%4.png").arg(g_out, g_prefix).arg(++g_n, 2, 10, QLatin1Char('0')).arg(name);
}

static void shot(QWidget *w, const QString &name) {
    settle(120);
    const QString p = path(name);
    w->grab().save(p);
    g_log << "  " << p << "\n";
    g_log.flush();
}

// The window with popup menus painted where they are on screen.
// The offscreen screen is small, so Qt clamps popups; paint each one where it
// would open on a real screen (`at`, window coordinates; null = where it is).
static void shotWithPopups(QWidget *window, const QList<QPair<QWidget *, QPoint>> &popups, const QString &name) {
    settle(200);
    QImage img = window->grab().toImage();
    QPainter p(&img);
    for (const auto &pp : popups) {
        QWidget *popup = pp.first;
        if (!popup || !popup->isVisible()) continue;
        const QPoint at = pp.second.isNull() ? window->mapFromGlobal(popup->mapToGlobal(QPoint(0, 0))) : pp.second;
        p.drawPixmap(at, popup->grab());
    }
    p.end();
    const QString file = path(name);
    img.save(file);
    g_log << "  " << file << "\n";
    g_log.flush();
}

static QDialog *findDialog(const QString &objectName) {
    for (QWidget *w : QApplication::topLevelWidgets())
        if (w->isVisible() && w->objectName() == objectName) return qobject_cast<QDialog *>(w);
    return nullptr;
}

static bool idle(MainWindow &w) {
    return !w.client()->isBusy() && !w.client()->hasQuietWork();
}

static void runAndWait(MainWindow &w, const QString &line, int ms) {
    g_log << "> " << line << "\n";
    g_log.flush();
    w.runCommand(line);
    settle(100);
    if (!waitFor([&]() { return idle(w); }, ms)) g_log << "  (timed out waiting for " << line << ")\n";
    settle(400);
}

static void tourMenus(MainWindow &w) {
    // Hermes menu with one group open (and optionally one command's choices).
    QMenuBar *bar = w.menuBar();
    auto hermesShot = [&](const QString &groupId, const QString &command, const QString &name) {
        QAction *hermesAction = w.hermesMenu()->menuAction();
        const QRect r = bar->actionGeometry(hermesAction);
        const QPoint hermesAt = bar->mapTo(&w, r.bottomLeft());
        w.hermesMenu()->popup(bar->mapToGlobal(r.bottomLeft()));
        settle(150);
        QMenu *sub = nullptr;
        QAction *subAction = nullptr;
        for (QAction *a : w.hermesMenu()->actions())
            if (a->menu() && a->property("catalogGroup").toString() == groupId) { sub = a->menu(); subAction = a; break; }
        if (!sub)
            for (QAction *a : w.hermesMenu()->actions()) if (a->menu()) { sub = a->menu(); subAction = a; break; }
        QPoint subAt, cmdAt;
        QMenu *cmdMenu = nullptr;
        if (sub) {
            w.hermesMenu()->setActiveAction(subAction);
            const QRect ar = w.hermesMenu()->actionGeometry(subAction);
            subAt = hermesAt + QPoint(w.hermesMenu()->width() - 4, ar.top() - 4);
            sub->popup(w.hermesMenu()->mapToGlobal(QPoint(w.hermesMenu()->width() - 4, ar.top() - 4)));
            settle(100);
            for (QAction *a : sub->actions())
                if (!command.isEmpty() && a->menu() && a->property("catalogCommand").toString() == command) {
                    sub->setActiveAction(a);
                    const QRect cr = sub->actionGeometry(a);
                    cmdMenu = a->menu();
                    cmdAt = subAt + QPoint(sub->width() - 4, cr.top() - 4);
                    cmdMenu->popup(sub->mapToGlobal(QPoint(sub->width() - 4, cr.top() - 4)));
                    break;
                }
        }
        shotWithPopups(&w, {{w.hermesMenu(), hermesAt}, {sub, subAt}, {cmdMenu, cmdAt}}, name);
        if (cmdMenu) cmdMenu->hide();
        if (sub) sub->hide();
        w.hermesMenu()->hide();
    };
    hermesShot(QStringLiteral("model"), QString(), QStringLiteral("hermes-menu"));
    hermesShot(QStringLiteral("automation"), QStringLiteral("goal"), QStringLiteral("hermes-menu-automation"));

    // Session menu (app actions + Hermes session commands).
    const QRect sr = bar->actionGeometry(w.sessionMenu()->menuAction());
    w.sessionMenu()->popup(bar->mapToGlobal(sr.bottomLeft()));
    shotWithPopups(&w, {{w.sessionMenu(), bar->mapTo(&w, sr.bottomLeft())}}, "session-menu");
    w.sessionMenu()->hide();
}

static void tourDialogs(MainWindow &w, bool real) {
    // Command palette.
    w.palette()->open();
    shot(&w, "palette");
    w.palette()->setQuery(QStringLiteral("model"));
    shot(&w, "palette-search");
    w.palette()->closeOverlay();

    // Slash suggestion menu inside the composer: the composer keeps the text
    // and focus; the menu floats above it without dimming the window.
    w.chat()->setComposerText(QStringLiteral("/tit"));
    shot(&w, "composer-slash-menu");
    w.chat()->setComposerText(QString());

    // A command with one-click choices, and one with a required argument.
    QString withChoices, required;
    for (const auto &c : w.catalog()->commands()) {
        if (withChoices.isEmpty() && c.choices().size() >= 3 && !c.requiresArgs()) withChoices = c.name;
        if (required.isEmpty() && c.requiresArgs()) required = c.name;
    }
    for (const QString &name : {withChoices, required}) {
        if (name.isEmpty()) continue;
        QDialog *d = w.createCommandDialog(name);
        d->show();
        shot(d, "command-dialog-" + name);
        d->deleteLater();
    }

    // Native command surfaces (light and dark tours both run this).
    const QStringList native = {"model", "reasoning", "approvals", "personality", "title",
                                "new", "undo", "retry", "compress", "status", "usage",
                                "context", "version", "tools", "save", "plan", "queue", "steer", "yolo",
                                "goal", "heartbeat", "loop", "agents", "memory", "skills",
                                "rollback", "snapshot", "debug", "insights", "diff",
                                "cron", "suggestions", "blueprint",
                                "busy", "autoprune", "codex-runtime",
                                "bg", "btw", "moa", "refine", "review", "learn", "init",
                                "resume", "bundles", "plugins", "toolsets",
                                "curator", "kanban", "subscription", "topup",
                                "reload", "reload-mcp", "reload-skills"};
    for (const QString &name : native) {
        QDialog *d = w.createCommandDialog(name);
        if (auto *host = qobject_cast<CommandHostDialog *>(d)) {
            if (name == QLatin1String("model") || name == QLatin1String("reasoning")
                || name == QLatin1String("fast")) {
                host->setConfigOptions(w.client()->configOptions(), w.client()->availableModels());
            }
            if (name == QLatin1String("status") || name == QLatin1String("usage")
                || name == QLatin1String("context") || name == QLatin1String("version")
                || name == QLatin1String("tools")) {
                host->setBodyText(QStringLiteral("Session  demo\nModel    fake/model\nReasoning  medium"));
            }
            if (name == QLatin1String("personality")) {
                host->setPickerItems({
                    {QStringLiteral("none"), QStringLiteral("none"), {}, {}},
                    {QStringLiteral("concise"), QStringLiteral("concise"), {}, {}},
                    {QStringLiteral("kawaii"), QStringLiteral("kawaii"), {}, {}},
                }, QStringLiteral("concise"));
            }
            if (host->plan().archetype == CommandArchetype::LivePanel) {
                const QHash<QString, QString> reports = {
                    {QStringLiteral("goal"), QStringLiteral("⊙ Goal (active, 0/20 turns, 2 subgoals): Write release notes\nSubgoals:\n  1. Draft the changelog\n  2. Add screenshots")},
                    {QStringLiteral("heartbeat"), QStringLiteral("♥ Heartbeat (every 10m, next in ~60s): check the inbox")},
                    {QStringLiteral("loop"), QStringLiteral("Loop every 15m (3 ticks remaining): summarize new mail")},
                    {QStringLiteral("queue"), QStringLiteral("2 prompts queued\n    1. Review the latest diff\n    2. then write tests")},
                    {QStringLiteral("agents"), QStringLiteral("Agents:\n  1. worker-1  running  summarize the log")},
                    {QStringLiteral("memory"), QStringLiteral("memory.write_approval = on\n  mem01  Remember the project uses Qt 5")},
                    {QStringLiteral("skills"), QStringLiteral("Installed skills:\n  1. arxiv  Search arXiv papers by keyword.\nPending skill writes:\n  sk01  Write a skill note about ACP sessions")},
                    {QStringLiteral("rollback"), QStringLiteral("Checkpoints:\n  1. a1b2c3d  2026-11-20 17:01  before edit\n  2. d4e5f6a  2026-11-20 17:10  after tools")},
                    {QStringLiteral("snapshot"), QStringLiteral("Snapshots:\n  1. snap-1  3 files  12K  before refactor")},
                    {QStringLiteral("debug"), QStringLiteral("Debug report\n------------\nHermes  test-agent\nSession  demo\nPlatform  linux")},
                    {QStringLiteral("insights"), QStringLiteral("Usage insights (7 days)\n  Prompts   12\n  Tokens    8,432\n  Errors    0")},
                    {QStringLiteral("diff"), QStringLiteral("Diff --stat\n README.md | 4 ++++\n 1 file changed, 4 insertions(+)")},
                    {QStringLiteral("cron"), QStringLiteral("Scheduled tasks:\n  1. job-1  active  every 1h  status ping")},
                    {QStringLiteral("suggestions"), QStringLiteral("Suggestions:\n  1. Add a README section on ACP\n  2. Extract the live panel into its own file")},
                    {QStringLiteral("blueprint"), QStringLiteral("Blueprints:\n  1. weekly-review  Recurring weekly review session\n  2. bug-triage  Triage open issues")},
                };
                const QString report = reports.value(name);
                if (!report.isEmpty()) host->ingestReport(name, report);
                if (name == QLatin1String("goal"))
                    host->ingestReport(QStringLiteral("subgoal"),
                                       QStringLiteral("Subgoals:\n  1. Draft the changelog\n  2. Add screenshots"));
            }
        }
        d->show();
        QSize minSize(560, 360);
        if (auto *host = qobject_cast<CommandHostDialog *>(d)) {
            if (host->plan().archetype == CommandArchetype::Confirm
                || host->plan().archetype == CommandArchetype::TextPrompt)
                minSize = QSize(560, 0);
            else if (host->plan().archetype == CommandArchetype::Picker
                     || host->plan().archetype == CommandArchetype::LivePanel)
                minSize = QSize(560, 560);
        }
        d->resize(d->sizeHint().expandedTo(minSize));
        shot(d, "command-ui-" + name);
        d->deleteLater();
    }
    QDialog *console = CommandDialog::console(&w, QStringLiteral("/goal draft the changelog"));
    console->show();
    shot(console, "command-console");
    console->deleteLater();

    // Files panel: the workspace, read-only, with a preview.
    if (QAction *files = w.action(QStringLiteral("app:files"))) {
        files->setChecked(true);
        QMetaObject::invokeMethod(&w, "onPaletteAction", Q_ARG(QString, QStringLiteral("app:files")));
        settle(500);
        shot(&w, "files-panel");
        files->setChecked(false);
        QMetaObject::invokeMethod(&w, "onPaletteAction", Q_ARG(QString, QStringLiteral("app:files")));
        settle(200);
    }

    // Unified workspace picker (Locations browser with host badges) and the
    // sshfs Connect-to-server dialog.
    if (QDialog *wp = w.createWorkspacePicker(&w)) {
        wp->show();
        settle(250);
        shot(wp, "workspace-picker");
        wp->close();
        wp->deleteLater();
    }
    {
        ConnectDialog cd(&w);
        cd.show();
        settle(150);
        shot(&cd, "connect-dialog");
        cd.close();
    }

    // Settings pages.
    {
        // Demo config history for the Config Versions page screenshot: a
        // couple of meaningful commits in the isolated temp home.
        QSettings().sync();
        if (!real) {
            QFile cfg(QDir(qgetenv("HERMES_HOME")).filePath(QStringLiteral("config.yaml")));
            if (cfg.open(QIODevice::WriteOnly)) {
                cfg.write("# demo Hermes config\nmodel:\n  provider: custom\n  default: fake/model\n");
                cfg.close();
            }
            ConfigHistory::instance().snapshot(QStringLiteral("Initial configuration snapshot"), false);
            if (cfg.open(QIODevice::WriteOnly)) {
                cfg.write("# demo Hermes config\nmodel:\n  provider: custom\n  default: qwen-demo\n");
                cfg.close();
            }
            ConfigHistory::instance().snapshot(
                QStringLiteral("model.default: fake/model -> qwen-demo"), false);
        } else {
            ConfigHistory::instance().snapshot(QStringLiteral("Initial configuration snapshot"), true);
            ConfigHistory::instance().snapshot(QStringLiteral("Manual snapshot by user"), true);
        }
    }
    SettingsDialog *s = w.openSettings(QStringLiteral("appearance"));
    s->resize(980, 720);
    for (const char *page : {"appearance", "session", "agent", "provider", "connection", "localmodel", "config", "confighistory", "shortcuts"}) {
        s->showPage(QString::fromLatin1(page));
        if (QLatin1String(page) == QLatin1String("config")) {
            s->loadConfiguration();
            waitFor([&]() { return s->configurationLoaded(); }, real ? 30000 : 8000);
            settle(real ? 1500 : 400);
        }
        if (QLatin1String(page) == QLatin1String("confighistory")) {
            s->refreshConfigHistory();
            settle(250);
        }
        if (QLatin1String(page) == QLatin1String("agent")) settle(real ? 1500 : 400);
        shot(s, QStringLiteral("settings-%1").arg(QLatin1String(page)));
    }
    s->close();
    settle();
}

int main(int argc, char **argv) {
    QStringList args;
    for (int i = 1; i < argc; ++i) args << QString::fromLocal8Bit(argv[i]);
    auto arg = [&](const QString &flag, const QString &def) {
        const int i = args.indexOf(flag);
        return i >= 0 && i + 1 < args.size() ? args[i + 1] : def;
    };
    const bool real = args.contains(QStringLiteral("--real"));
    const QString themeName = arg(QStringLiteral("--theme"), QStringLiteral("dark"));
    const QString sizeArg = arg(QStringLiteral("--size"), QStringLiteral("1280x820"));
    const QStringList wh = sizeArg.split(QLatin1Char('x'));
    if (wh.size() == 2 && wh.at(0).toInt() > 0 && wh.at(1).toInt() > 0)
        g_size = QSize(wh.at(0).toInt(), wh.at(1).toInt());
    g_out = QDir(arg(QStringLiteral("--out"), QStringLiteral("screenshots"))).absolutePath();
    g_prefix = (real ? QStringLiteral("real-") : QStringLiteral("mock-")) + themeName;
    QDir().mkpath(g_out);

    // Isolated Consiglio settings (never the user's). Also isolate Hermes's
    // home so the tour never reads or snapshots the real ~/.hermes.
    QTemporaryDir config;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QTemporaryDir hermesHome;
    QDir().mkpath(hermesHome.path());
    if (!real) qputenv("HERMES_HOME", hermesHome.path().toUtf8());
    QTemporaryDir fakeDir;
    QTemporaryDir mediaDir;
    if (!real) {
        g_mediaPng = mediaDir.filePath(QStringLiteral("red.png"));
        QImage red(160, 96, QImage::Format_ARGB32);
        red.fill(QColor(208, 32, 32, 255));
        red.save(g_mediaPng);
        g_mediaMp4 = mediaDir.filePath(QStringLiteral("clip.mp4"));
        const QString fixtureMp4 = QFileInfo(QStringLiteral(FAKE_ACP_SCRIPT)).dir()
                                       .filePath(QStringLiteral("data/clip.mp4"));
        if (QFileInfo::exists(fixtureMp4)) QFile::copy(fixtureMp4, g_mediaMp4);
        const QString wrapper = fakeDir.filePath(QStringLiteral("hermes"));
        QFile f(wrapper);
        f.open(QIODevice::WriteOnly);
        f.write(QStringLiteral("#!/bin/sh\nexport FAKE_ACP_VERSION=0.23.3 FAKE_ACP_FULL_COMMANDS=1 FAKE_ACP_SESSIONS=many FAKE_ACP_STATUS_TEXT='Providers: Custom endpoint'\n"
                               "exec python3 '%1' \"$@\"\n").arg(QStringLiteral(FAKE_ACP_SCRIPT)).toUtf8());
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        qputenv("PATH", fakeDir.path().toUtf8() + ":" + qgetenv("PATH"));
        qunsetenv("HERMES_BIN");
    }

    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Consiglio"));
    app.setOrganizationName(QStringLiteral("Aniviza"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    QSettings().setValue(QStringLiteral("appearance/theme"), themeName);
    QSettings().setValue(QStringLiteral("session/workspace"), QDir::currentPath());
    QSettings().remove(QStringLiteral("tabs"));
    Theme::instance().setMode(Theme::modeFromName(themeName));
    Theme::instance().apply(&app);
    if (const double s = arg(QStringLiteral("--scale"), QString()).toDouble()) {
        if (s >= 0.85 && s <= 1.6) Theme::instance().setScale(s);
    }

    g_log << "Tour: " << (real ? "real Hermes" : "fake agent") << ", theme " << themeName << " → " << g_out << "\n";

    MainWindow::Options opts;
    opts.centerOnScreen = false;
    MainWindow w(opts);
    w.resize(g_size);
    w.move(0, 0);
    w.show();
    QTest::qWait(30);
    shot(&w, "connecting");

    if (!waitFor([&]() { return w.client()->isConnected(); }, real ? 60000 : 10000)) {
        g_log << "Could not connect: " << w.stateText() << "\n";
        shot(&w, "connect-failed");
        return 1;
    }
    settle(600);
    shot(&w, "no-session");

    w.startNewSession();
    waitFor([&]() { return w.client()->isReady(); }, real ? 60000 : 10000);
    waitFor([&]() { return idle(w) && w.catalog()->listingComplete(); }, real ? 60000 : 10000);
    settle(500);
    g_log << "Catalog: " << w.catalog()->count() << " commands\n";
    shot(&w, "session-ready");

    runAndWait(w, QStringLiteral("hello world"), real ? 180000 : 10000);
    shot(&w, "hello-world");
    for (ChatBlock *b : w.chat()->blocks())
        if (b->kind() == ChatBlock::Agent) g_log << "  Hermes replied: " << b->plainText().left(300).replace('\n', ' ') << "\n";

    if (!real) {
        runAndWait(w, QStringLiteral("demo: what's in src and how do I build it?"), 10000);
        shot(&w, "rich-turn");
        // Selection action bubble + quoted context block above the composer.
        {
            ChatBlock *agent = nullptr;
            for (ChatBlock *b : w.chat()->blocks())
                if (b->kind() == ChatBlock::Agent && b->plainText().contains(QStringLiteral("The client lives"))) agent = b;
            auto *body = agent ? agent->findChild<QTextEdit *>(QStringLiteral("agentBody")) : nullptr;
            if (body) {
                const QString full = body->toPlainText();
                const int pos = full.indexOf(QStringLiteral("The client lives"));
                const QString needle = QStringLiteral("The client lives in src/. To build it:");
                int len = full.indexOf(needle) >= 0 ? needle.size() : 36;
                if (pos >= 0 && pos + len <= full.size()) {
                    QTextCursor c(body->document());
                    c.setPosition(pos);
                    c.setPosition(pos + len, QTextCursor::KeepAnchor);
                    body->setTextCursor(c);
                    settle(250);
                    shot(&w, "selection-bubble");
                    if (auto *quoteBtn = w.chat()->selectionBubble()
                                            ? w.chat()->selectionBubble()->findChild<QPushButton *>(QStringLiteral("selectionBubbleQuote"))
                                            : nullptr) {
                        quoteBtn->click();
                        w.chat()->setComposerText(QStringLiteral("Explain this build step"));
                        settle(250);
                        shot(&w, "composer-quote");
                        w.chat()->clearQuote();
                        w.chat()->setComposerText(QString());
                        settle(100);
                    }
                }
            }
        }
        // Multi-session tabs: a second tab with its own session and transcript.
        runAndWait(w, QStringLiteral("/title Build walkthrough"), 10000);
        w.newTab();
        waitFor([&]() { return w.client()->isReady(); }, 10000);
        waitFor([&]() { return idle(w); }, 10000);
        runAndWait(w, QStringLiteral("/title Release notes"), 10000);
        runAndWait(w, QStringLiteral("hello world"), 10000);
        settle(300);
        shot(&w, "two-tabs");
        w.activateTab(0);
        settle(400);
        shot(&w, "two-tabs-switch");
        w.activateTab(1);
        settle(300);
        // Tab context menu and the real /title rename dialog (prefilled).
        if (QMenu *tabMenu = w.createTabMenu(1)) {
            QWidget *tabBtn = w.tabButton(1);
            const QPoint at = tabBtn ? tabBtn->mapTo(&w, QPoint(0, tabBtn->height() + 2))
                                     : QPoint(300, 56);
            tabMenu->popup(w.mapToGlobal(at));
            settle(150);
            shotWithPopups(&w, {{tabMenu, at}}, "tabs-context-menu");
            tabMenu->hide();
            tabMenu->deleteLater();
        }
        if (QDialog *rename = w.createCommandDialog(QStringLiteral("title"))) {
            rename->show();
            rename->resize(rename->sizeHint().expandedTo(QSize(560, 360)));
            settle(200);
            shot(rename, "tab-rename-dialog");
            rename->deleteLater();
        }
        w.runCommand(QStringLiteral("slow"));
        settle(1200);
        shot(&w, "busy");
        w.action(QStringLiteral("app:stop"))->trigger();
        waitFor([&]() { return idle(w); }, 10000);
        settle(300);
        shot(&w, "stopped");
    } else {
        runAndWait(w, QStringLiteral("/status"), 60000);
        shot(&w, "status-command");
        runAndWait(w, QStringLiteral("/tools"), 60000);
        shot(&w, "tools-command");
    }

    // /goal opens the Goal live panel; a typed line in chat still works.
    {
        QDialog *d = w.createCommandDialog(QStringLiteral("goal"));
        if (auto *host = qobject_cast<CommandHostDialog *>(d)) {
            host->ingestReport(QStringLiteral("goal"),
                               QStringLiteral("No active goal. Set one with /goal <text>."));
            host->setLiveAction(QStringLiteral("set"));
            host->setTextArgument(QStringLiteral("Write release notes for 0.1 with a changelog"));
        }
        d->show();
        d->resize(d->sizeHint().expandedTo(QSize(560, 520)));
        shot(d, "command-dialog-goal");
        d->deleteLater();
    }
    runAndWait(w, QStringLiteral("/goal Write release notes for 0.1 with a changelog"), real ? 240000 : 10000);
    settle(400);
    shot(&w, "goal-command");

    tourMenus(w);
    tourDialogs(w, real);

    runAndWait(w, QStringLiteral("/goal pause"), real ? 60000 : 5000);
    shot(&w, "goal-pause-command");

    if (!real) {
        w.runCommand(QStringLiteral("permission"));
        waitFor([&]() { return findDialog(QStringLiteral("permissionDialog")) != nullptr; }, 5000);
        if (QDialog *p = findDialog(QStringLiteral("permissionDialog"))) {
            shot(p, "permission");
            p->reject();
        }
        waitFor([&]() { return idle(w); }, 5000);
    }

    w.resize(800, 720);
    settle(400);
    shot(&w, "narrow");
    w.resize(g_size);
    settle(300);

    if (!real) {
        // #159 / #158: syntax-highlighted transcript code and composer spell check.
        w.chat()->appendAgentReply(QStringLiteral(
            "Syntax highlighting demo:\n\n"
            "```python\n# Build the client\ndef build(target: str) -> int:\n    print(f\"building {target}\")\n    return 42\n```\n\n"
            "```json\n{\"name\": \"consiglio\", \"ok\": true, \"count\": 3}\n```\n\n"
            "```diff\n@@ -1,2 +1,2 @@\n-old line\n+new line\n```\n"));
        settle(300);
        shot(&w, "syntax-highlighting");
        // #199: inline image + video from existing local media.
        if (!g_mediaPng.isEmpty() && !g_mediaMp4.isEmpty()) {
            w.chat()->appendAgentReply(QStringLiteral("Here is the screenshot:\n\n![Red tile](%1)")
                                           .arg(g_mediaPng));
            settle(450);
            shot(&w, "chat-inline-image");
            w.chat()->appendAgentReply(QStringLiteral("And the clip: %1").arg(g_mediaMp4));
            settle(450);
            shot(&w, "chat-inline-video");
        }
        // #169: clickable links in rendered markdown + link context menu.
        const QString linkUrl = QStringLiteral("https://hermes-agent.nousresearch.com/docs");
        w.chat()->appendAgentReply(QStringLiteral(
            "Documentation lives at [Hermes docs](%1) and you can [email support](mailto:help@example.com).")
            .arg(linkUrl));
        settle(300);
        shot(&w, "chat-links");
        for (ChatBlock *b : w.chat()->blocks()) {
            if (b->kind() != ChatBlock::Agent || !b->plainText().contains(QStringLiteral("Hermes docs"))) continue;
            QMenu *linkMenu = b->linkContextMenu(linkUrl, b);
            const QSize ms = linkMenu->sizeHint();
            const QPoint anchor = b->mapTo(&w, QPoint(40, 20));
            QPoint at = anchor + QPoint(24, 18);
            at.setX(qBound(12, at.x(), qMax(12, w.width() - ms.width() - 12)));
            at.setY(qBound(12, at.y(), qMax(12, w.height() - ms.height() - 12)));
            linkMenu->popup(w.mapToGlobal(at));
            settle(150);
            shotWithPopups(&w, {{linkMenu, at}}, "chat-links-menu");
            linkMenu->hide();
            linkMenu->deleteLater();
            break;
        }
        w.chat()->setComposerText(QStringLiteral(
            "Teh quick brown foz jumps over the lazy dog. See https://example.com or /usr/bin/foo and `helo` for details."));
        settle(250);
        shot(&w, "spellcheck-composer");
        if (auto *input = w.chat()->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"))) {
            const int idx = input->toPlainText().indexOf(QStringLiteral("Teh"));
            QTextCursor c(input->document());
            c.setPosition(idx + 1);
            const QPoint vp = input->cursorRect(c).center();
            QMenu *menu = w.chat()->composerContextMenu(vp, &w);
            const QSize ms = menu->sizeHint();
            QPoint at = input->viewport()->mapTo(&w, vp) + QPoint(18, 14);
            at.setX(qBound(12, at.x(), qMax(12, w.width() - ms.width() - 12)));
            at.setY(qBound(12, at.y(), qMax(12, w.height() - ms.height() - 12)));
            menu->popup(w.mapToGlobal(at));
            settle(150);
            shotWithPopups(&w, {{menu, at}}, "spellcheck-menu");
            menu->hide();
            menu->deleteLater();
            w.chat()->setComposerText(QString());
        }
        settle(150);

        w.runCommand(QStringLiteral("crash"));
        waitFor([&]() { return w.stateText().contains(QStringLiteral("Reconnect")); }, 5000);
        settle(100);
        shot(&w, "reconnecting");
        waitFor([&]() { return w.client()->isReady(); }, 15000);
        settle(600);
        shot(&w, "restored");

        MainWindow::Options bad;
        bad.executable = QStringLiteral("/nonexistent/hermes");
        bad.centerOnScreen = false;
        MainWindow failed(bad);
        failed.resize(g_size);
        failed.show();
        waitFor([&]() { return failed.stateText() == QObject::tr("Not connected"); }, 8000);
        settle(500);
        shot(&failed, "failed");
    }
    if (real) {
        // Leave the real Hermes tidy: stop any running turn and clear the goal set above.
        if (!idle(w)) { w.action(QStringLiteral("app:stop"))->trigger(); waitFor([&]() { return idle(w); }, 30000); }
        runAndWait(w, QStringLiteral("/goal clear"), 30000);
    }
    g_log << "Done: " << g_n << " screenshots\n";
    return 0;
}
