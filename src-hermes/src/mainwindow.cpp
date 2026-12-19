#include "mainwindow.h"
#include "spellcheck.h"
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QSaveFile>
#include "appsandbox.h"
#include "confighistory.h"

#include "commanddialog.h"
#include "commandui.h"
#include "commandlivehosts.h"
#include "hermescli.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "hermessetup.h"
#include "hermessetupdialog.h"
#include "hermesconfig.h"
#include "localproviderpanel.h"
#include "localprovider.h"
#include "hermesremote.h"
#include "hostmanager.h"
#include "providerstate.h"
#include "locations.h"
#include "remotemount.h"
#include "sessionmetrics.h"
#include "settingsdialog.h"
#include "sparkline.h"
#include "theme.h"
#include "uiutil.h"
#include "workspacepicker.h"

#include <QAction>
#include <QProcess>
#include <QTimer>
#include <QActionGroup>
#include <QApplication>
#include <QContextMenuEvent>
#include <QFrame>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QWheelEvent>
#include <QCloseEvent>
#include <QComboBox>
#include <QRegularExpression>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QScopedPointer>
#include <QStyle>
#include <QStyleOptionComboBox>
#include <QStylePainter>
#include <functional>
#include <QDir>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QSettings>
#include <QSplitter>
#include <QStatusBar>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>

namespace {

const char *kDocsUrl = "https://hermes-agent.nousresearch.com/docs/";
const char *kInstallUrl = "https://hermes-agent.nousresearch.com/docs/getting-started/installation";
constexpr int kMaxDiscoveryPages = 30;

Theme &theme() { return Theme::instance(); }

// A short, human form of a token count: 950, 12.4k, 1.2M.
QString shortCount(qint64 n) {
    if (n < 1000) return QString::number(n);
    if (n < 1000000) return QString::number(n / 1000.0, 'f', n < 10000 ? 1 : 0) + QLatin1Char('k');
    return QString::number(n / 1000000.0, 'f', 1) + QLatin1Char('M');
}

// Path `path` relative to `base` (both absolute). Qt5 lacks QDir::relativePath
// for this use, so walk the components.
QString relativeToCwd(const QString &base, const QString &path) {
    auto split = [](const QString &p) {
        QStringList parts;
        for (const QString &seg : p.split('/')) if (!seg.isEmpty()) parts << seg;
        return parts;
    };
    const QStringList b = split(QDir::cleanPath(base));
    const QStringList t = split(QDir::cleanPath(path));
    int common = 0;
    while (common < b.size() && common < t.size() && b[common] == t[common]) ++common;
    QStringList result;
    for (int i = 0; i < b.size() - common; ++i) result << QStringLiteral("..");
    result.append(t.mid(common));
    return result.join('/');
}

} // namespace

// ─── Permission dialog ────────────────────────────────────────────────────
// Hermes asks before dangerous commands. Offers exactly the options it sent
// (their ids are opaque and may change between versions); the look comes from
// the option kind and unknown kinds are neutral. Reject is the safe default.
class PermissionDialog : public QDialog {
public:
    PermissionDialog(const AcpClient::PermissionRequest &request, QWidget *parent)
        : QDialog(parent) {
        setObjectName(QStringLiteral("permissionDialog"));
        setWindowTitle(tr("Approval Needed"));
        setModal(true);
        Theme &t = theme();
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(t.px(22), t.px(20), t.px(22), t.px(18));
        outer->setSpacing(t.px(12));

        auto *head = new QHBoxLayout;
        head->setSpacing(t.px(12));
        auto *icon = new QLabel(this);
        icon->setPixmap(t.pixmap(QStringLiteral("shield"), t.px(28), t.tokens().warning));
        icon->setAlignment(Qt::AlignTop);
        head->addWidget(icon, 0, Qt::AlignTop);
        auto *titles = new QVBoxLayout;
        titles->setSpacing(t.px(4));
        auto *title = new QLabel(tr("Hermes wants your approval"), this);
        title->setProperty("role", "heading");
        auto *sub = new QLabel(tr("Review what it is about to do. Nothing runs until you choose."), this);
        sub->setProperty("role", "muted");
        sub->setWordWrap(true);
        titles->addWidget(title);
        titles->addWidget(sub);
        head->addLayout(titles, 1);
        outer->addLayout(head);

        const QString what = request.title.isEmpty() ? tr("Hermes requests permission.") : request.title;
        auto *card = new QLabel(ui::maskSecrets(what), this);
        card->setObjectName(QStringLiteral("permissionCommand"));
        card->setProperty("role", "mono");
        card->setWordWrap(true);
        card->setTextInteractionFlags(Qt::TextSelectableByMouse);
        card->setTextFormat(Qt::PlainText);
        card->setStyleSheet(QStringLiteral("QLabel { background: %1; border: 1px solid %2; border-radius: %3px; padding: %4px; }")
                                .arg(t.tokens().code.name(QColor::HexArgb), t.tokens().border.name(QColor::HexArgb))
                                .arg(t.px(8)).arg(t.px(10)));
        ui::describe(card, tr("Requested action"), what);
        outer->addWidget(card);
        if (!request.detail.isEmpty() && request.detail != request.title) {
            auto *detail = new QLabel(ui::maskSecrets(request.detail.left(2000)), this);
            detail->setProperty("role", "muted");
            detail->setWordWrap(true);
            detail->setTextFormat(Qt::PlainText);
            detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
            outer->addWidget(detail);
        }

        auto *row = new QHBoxLayout;
        row->setSpacing(t.px(8));
        QList<QPushButton *> rejects, others;
        QPushButton *firstReject = nullptr;
        for (const auto &opt : request.options) {
            auto *b = new QPushButton(opt.name.isEmpty() ? opt.optionId : opt.name, this);
            b->setProperty("acpOptionId", opt.optionId);
            b->setCursor(Qt::PointingHandCursor);
            b->setAutoDefault(false);
            if (opt.kind.startsWith(QLatin1String("reject"))) {
                b->setProperty("role", "danger");
                rejects << b;
                if (!firstReject) { firstReject = b; m_rejectChoice = opt.optionId; }
                ui::describe(b, b->text(), tr("Don't allow this (%1)").arg(opt.kind));
            } else {
                if (opt.kind == QLatin1String("allow_once")) b->setProperty("role", "primary");
                others << b;
                ui::describe(b, b->text(), opt.kind.isEmpty() ? b->text() : tr("%1 (%2)").arg(b->text(), opt.kind));
            }
            connect(b, &QPushButton::clicked, this, [this, b]() {
                m_choice = b->property("acpOptionId").toString();
                accept();
            });
        }
        for (auto *b : rejects) row->addWidget(b);
        row->addStretch(1);
        for (auto *b : others) row->addWidget(b);
        outer->addLayout(row);
        if (firstReject) { firstReject->setDefault(true); firstReject->setFocus(); }
        setMinimumWidth(t.px(460));
        ui::fitOnShow(this);
    }
    QString choice() const { return m_choice; }

    // Esc (and the window close button) must resolve the pending permission
    // request, not just hide the dialog. Prefer the agent's own Deny option so
    // it gets a definite "selected reject" answer and ends the turn; fall back
    // to the protocol's "cancelled" outcome only if no reject option exists.
    void reject() override {
        if (!m_rejectChoice.isEmpty()) {
            m_choice = m_rejectChoice;
            accept();
            return;
        }
        QDialog::reject();
    }

private:
    QString m_choice;
    QString m_rejectChoice;
};

// A tab in the strip: big hit target, status dot, 15px title, >=28px close.
class TabFrame : public QFrame {
public:
    explicit TabFrame(QWidget *parent = nullptr) : QFrame(parent) {
        setObjectName(QStringLiteral("sessionTab"));
        setAttribute(Qt::WA_StyledBackground);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setMinimumHeight(Theme::instance().px(36));
        setMaximumHeight(Theme::instance().px(40));
    }
    std::function<void()> onActivate;
    std::function<void()> onCloseRequested;
    std::function<void()> onRename;
    std::function<void(const QPoint &)> onContextMenu;

protected:
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && onActivate) onActivate();
        else if (e->button() == Qt::MiddleButton && onCloseRequested) onCloseRequested();
        QFrame::mousePressEvent(e);
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && onRename) {
            onRename();
            e->accept();
            return;
        }
        QFrame::mouseDoubleClickEvent(e);
    }
    void contextMenuEvent(QContextMenuEvent *e) override {
        if (onContextMenu) onContextMenu(e->globalPos());
        e->accept();
    }
    void keyPressEvent(QKeyEvent *e) override {
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Space) {
            if (onActivate) onActivate();
            e->accept();
            return;
        }
        // The standard keyboard context-menu shortcuts: the Menu key and
        // Shift+F10 must open the same menu as right-click on the tab.
        const bool contextKey = e->key() == Qt::Key_Menu
            || (e->key() == Qt::Key_F10 && (e->modifiers() & Qt::ShiftModifier));
        if (contextKey) {
            if (onContextMenu) onContextMenu(mapToGlobal(QPoint(8, height())));
            e->accept();
            return;
        }
        QFrame::keyPressEvent(e);
    }
};

// The strip scrolls sideways (hidden scrollbar, wheel + auto-reveal of the
// active tab) so it stays usable when the window is narrow.
class TabScrollArea : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
protected:
    void wheelEvent(QWheelEvent *e) override {
        const int d = e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x();
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - d);
        e->accept();
    }
};

// ─── Construction ─────────────────────────────────────────────────────────

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) { init(Options()); }

MainWindow::MainWindow(const Options &options, QWidget *parent) : QMainWindow(parent) { init(options); }

MainWindow::~MainWindow() {
    // Clients are children of the window, but shut their processes down before
    // any widget starts to go away.
    for (const auto &tab : qAsConst(m_tabs))
        if (tab && tab->client) tab->client->shutdown();
}

void MainWindow::init(const Options &options) {
    setObjectName(QStringLiteral("mainWindow"));
    setWindowTitle(AppSandbox::isActive() ? tr("Consiglio · Hermes — Sandbox")
                                         : tr("Consiglio · Hermes"));
    setWindowIcon(QIcon(QStringLiteral(":/logo.svg")));
    m_executable = options.executable;
    // Keep the run executable in sync with this window's options (empty clears
    // any --hermes value left by a previous window in the same process).
    HermesCli::setRunExecutable(m_executable);
    m_offerProviderSetup = options.offerProviderSetup;

    const QScreen *screen = QGuiApplication::primaryScreen();
    const QSize available = screen ? screen->availableGeometry().size() : QSize(1440, 900);
    setMinimumSize(theme().px(720), theme().px(480));
    resize(qMin(qRound(available.width() * 0.82), theme().px(1500)),
           qMin(qRound(available.height() * 0.86), theme().px(980)));

    QSettings s;
    m_cwd = s.value(QStringLiteral("session/workspace")).toString();
    if (!m_cwd.isEmpty() && !QDir(m_cwd).exists()) m_cwd.clear();

    // Measurements Consiglio keeps itself (never conversation text). Loading is
    // best-effort: a missing or unreadable store must not stop the app.
    SessionMetrics::instance().load();

    // Settings written by the single-connection version become one host profile.
    HostManager::migrateLegacy();

    setupUI();
    setupActions();
    setupMenuBar();
    setupToolbar();
    setupStatusBar();

    // Every config-history operation (commit, fallback warning, failure) is
    // surfaced as a visible status-bar notice; the startup snapshot notice is
    // shown once the window is up.
    connect(&ConfigHistory::instance(), &ConfigHistory::notice, this,
            [this](const QString &text, bool warning) { showToast(text, warning ? 9000 : 6000); });
    // One propagation path for every Hermes-default change (Use This Model,
    // Configure Provider, Local Model, Configuration Set, Config Versions
    // restore, /model --global): panels observe ProviderState displays and
    // MainWindow starts a new session when connected+idle.
    ProviderState::instance().refreshHost();
    connect(&ProviderState::instance(), &ProviderState::globalDefaultApplied,
            this, &MainWindow::onGlobalDefaultApplied);
    connect(&ProviderState::instance(), &ProviderState::sessionModelChanged,
            this, [this](const QString &key) {
                if (m_client && ProviderState::sessionKey(m_client) == key) {
                    updateModelLabel();
                }
            });
    connect(&ProviderState::instance(), &ProviderState::hostChanged, this, [this]() {
        updateUiState();
        updateModelLabel();
    });
    const QString startupNotice = ConfigHistory::instance().takeStartupNotice();
    if (!startupNotice.isEmpty()) {
        QTimer::singleShot(0, this, [this, startupNotice]() {
            showToast(startupNotice, 9000);
        });
    }

    // Restored tabs: build the whole tab strip from the saved metadata at once
    // (titles, working directories, saved active index) but only start the
    // agent for the active tab. Background restored tabs stay as placeholders
    // and spawn + resume lazily when the user first selects them, instead of
    // launching one `hermes acp` process per saved tab during startup.
    int savedActive = 0;
    QList<RestoreEntry> saved;
    if (options.autoLaunch) saved = readRestoreEntries(&savedActive);
    if (saved.isEmpty()) {
        // One session tab exists from the start; the first session reuses it.
        auto first = createTab(m_cwd);
        m_activeTab = 0;
        m_client = first->client;
        m_chat = first->chat;
        m_stack->setCurrentWidget(m_chat);
        loadTabState(first.get());
    } else {
        for (const RestoreEntry &e : qAsConst(saved)) {
            auto tab = createTab(e.cwd);
            tab->lazy = true;
            tab->restoring = true;
            tab->restoreId = e.id;
            tab->resumeTitle = e.title;
            tab->title = e.title;
            tab->cwd = e.cwd;
            tab->pendingOpen = 2;
            tab->pendingResumeId = e.id;
            tab->pendingCwd = e.cwd;
            tab->conn = Conn::Connecting;
            if (tab->chat) tab->chat->setComposerEnabled(false, tr("Restoring saved session…"));
            updateTabChrome(tab.get());
        }
        m_activeTab = qBound(0, savedActive, m_tabs.size() - 1);
        const auto active = m_tabs.at(m_activeTab);
        active->lazy = false;
        m_client = active->client;
        m_chat = active->chat;
        m_stack->setCurrentWidget(m_chat);
        loadTabState(active.get());
    }

    // A catalog cached from the last run fills the menus instantly; it is
    // refreshed from the live agent once a session opens.
    m_catalog.loadCache();
    connect(&m_catalog, &CommandCatalog::changed, this, [this]() {
        rebuildCommandMenus();
        rebuildPalette();
        updateEmptyState();
    });
    rebuildCommandMenus();
    rebuildPalette();
    connect(&theme(), &Theme::changed, this, &MainWindow::restyle);

    m_conn = Conn::Connecting;
    updateUiState();
    if (options.autoLaunch) connectToHermes();
    else { m_conn = Conn::Failed; m_connError = tr("Not connected."); updateUiState(); }

    if (options.centerOnScreen && screen) {
        const QRect geo = screen->availableGeometry();
        move(geo.x() + (geo.width() - width()) / 2, geo.y() + (geo.height() - height()) / 2);
    }
    revealActiveTab();
}

QString MainWindow::currentLocalExecutable() const {
    if (!m_executable.isEmpty()) return m_executable;
    return HermesSetup::launchExecutable();
}

void MainWindow::connectToHermes() {
    if (!m_client) return;

    // A remote Hermes is found the same way the local one is: by asking, every
    // time. The lookup runs asynchronously so an unreachable host is an error
    // banner, not a frozen window.
    HostProfile host = HostManager::active();
    ProviderState::instance().refreshHost();
    const bool firstConnect = m_activeHostId.isEmpty();
    const bool hostSwitched = !firstConnect && host.id != m_activeHostId;

    // The requested host is already the live local connection (e.g. a remote
    // profile was made active in Settings but never connected, then the user
    // picked "Switch Hermes connection to This machine"). Reuse the running
    // transport/session instead of calling launch() over a live transport,
    // which AcpClient refuses with "Couldn't start Hermes.".
    if (!firstConnect && !hostSwitched && host.isLocal()
        && !m_client->isRemote() && m_client->isConnected()) {
        m_conn = Conn::Connected;
        m_connError.clear();
        if (m_rail) m_rail->setHost(host.displayName(), false);
        updateUiState();
        return;
    }

    m_conn = Conn::Connecting;
    m_connError.clear();
    updateUiState();

    if (hostSwitched || firstConnect) {
        m_activeHostId = host.id;
        // Host switch / startup: unmount any sshfs workspace mounts we own and
        // update the rail's clear host label.
        if (m_files) m_files->releaseRemote();
        RemoteMount::cleanupOwned();
        if (m_rail) m_rail->setHost(host.displayName(), !host.isLocal());
    }
    if (hostSwitched) resetTabsForHostSwitch();

    if (!host.isLocal()) {
        const QString dest = host.destination.trimmed();
        if (dest.isEmpty()) {
            m_conn = Conn::Failed;
            m_connError = tr("Settings → Connection: “%1” has no destination.").arg(host.displayName());
            updateUiState();
            return;
        }
        m_connError = tr("Looking for Hermes on %1…").arg(host.displayName());
        updateUiState();
        const QStringList opts = QProcess::splitCommand(host.options);
        QPointer<AcpClient> target(m_client);
        const QString hostId = host.id;
        HermesRemote::probeAsync(this, dest, opts, [this, dest, opts, target, hostId](const RemoteProbe &probe) {
            if (!target) return;
            if (HostManager::active().id != hostId) return;   // a newer switch won
            if (!probe.ok) {
                if (target == m_client) {
                    m_conn = Conn::Failed;
                    m_connError = tr("%1: %2").arg(dest, probe.text());
                    updateUiState();
                }
                return;
            }
            m_remoteDest = dest;
            m_remoteOpts = opts;
            m_remoteExe = probe.executable;
            // Stop whatever the active client was running (old host/transient
            // transport) before launching the remote agent over it, preserving
            // the session to restore on same-host retries.
            target->prepareRelaunch();
            target->setRemote(dest, opts, probe.executable);
            if (!target->launch()) {
                if (target == m_client) {
                    m_conn = Conn::Failed;
                    if (m_connError.isEmpty()) m_connError = tr("Couldn't start Hermes on %1.").arg(dest);
                    if (auto tab = activeTabShared()) {
                        if (tab->client == target) { tab->conn = Conn::Failed; tab->connError = m_connError; }
                    }
                    updateUiState();
                }
                return;
            }
            if (target == m_client) {
                m_conn = Conn::Connecting;
                m_connError.clear();
                updateUiState();
            }
        });
        return;
    }

    m_remoteDest.clear();
    m_remoteOpts.clear();
    m_remoteExe.clear();
    const QString exe = currentLocalExecutable();
    m_launchExe = exe;
    if (hostSwitched) {
        // resetTabsForHostSwitch() stopped every tab and marked the active one
        // to open a fresh session; startTabClient sets the local target and
        // launches without colliding with an old transport.
        if (auto tab = activeTabShared()) startTabClient(tab);
        else {
            m_client->clearRemote();
            if (!m_client->launch(exe)) {
                m_conn = Conn::Failed;
                if (m_connError.isEmpty()) m_connError = tr("Couldn't start Hermes.");
                updateUiState();
            }
        }
        return;
    }
    // Retry / first connect: never launch over a transport that is still alive
    // (launch() refuses while one runs, and retry used to repeat that failure).
    // prepareRelaunch() keeps an in-flight session so a same-host retry can
    // restore it; a failed launch (no transport) is left untouched.
    m_client->prepareRelaunch();
    m_client->clearRemote();
    if (!m_client->launch(exe)) {
        m_conn = Conn::Failed;
        if (m_connError.isEmpty()) m_connError = tr("Couldn't start Hermes.");
        updateUiState();
    }
}

void MainWindow::resetTabsForHostSwitch() {
    // Sessions are scoped to a host: tear down every tab's transport/session
    // from the previous host before connecting to the new one. The active tab
    // restarts immediately; the others become placeholders that spawn fresh on
    // their next activation, so switching hosts never leaves stale clients.
    if (m_busy) endTurnUi();
    m_busy = false;
    m_opening = false;
    m_active = false;
    m_sessionTitle.clear();
    if (m_stallTimer) m_stallTimer->stop();
    if (m_turnTimer) m_turnTimer->stop();
    const QString workspace = cwd();
    for (const auto &tab : qAsConst(m_tabs)) {
        if (!tab || !tab->alive) continue;
        if (tab->client) tab->client->shutdown();
        tab->busy = false;
        tab->opening = false;
        tab->active = false;
        tab->error = false;
        tab->errorMessage.clear();
        tab->noProvider = false;
        tab->conn = Conn::Connecting;
        tab->connError.clear();
        tab->restoring = false;
        tab->restoreId.clear();
        tab->resumeTitle.clear();
        tab->pendingTitle.clear();
        tab->pendingPrompt.clear();
        tab->pendingResumeId.clear();
        tab->pendingOpen = 1;
        tab->pendingCwd = tab->cwd.isEmpty() ? workspace : tab->cwd;
    }
    if (auto tab = activeTabShared()) {
        tab->lazy = false;
        tab->cwd = workspace;
        tab->pendingCwd = workspace;
        tab->pendingOpen = 1;
        tab->title.clear();
        if (tab->chat) {
            tab->chat->cancelRestoreReplay();
            tab->chat->clearConversation();
            tab->chat->hideBanner();
            tab->chat->setComposerEnabled(false, tr("Connecting to Hermes…"));
        }
        m_client = tab->client;
        m_chat = tab->chat;
        m_stack->setCurrentWidget(m_chat);
    }
    for (const auto &tab : qAsConst(m_tabs)) {
        if (!tab || !tab->alive || isActiveTab(tab.get())) continue;
        tab->lazy = true;
        tab->pendingResumeId.clear();
        if (tab->chat) tab->chat->setComposerEnabled(false, tr("Restoring saved session…"));
    }
    updateAllTabChromes();
    updateUiState();
}

void MainWindow::setupUI() {
    Theme &t = theme();
    auto *central = new QWidget(this);
    central->setObjectName(QStringLiteral("appCentral"));
    auto *layout = new QHBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_rail = new SessionRail(central);
    m_rail->setFixedWidth(t.px(268));
    m_rail->setWorkspace(m_cwd.isEmpty() ? QDir::homePath() : m_cwd);
    m_rail->setHost(HostManager::active().displayName(), !HostManager::active().isLocal());
    m_rail->setVisible(QSettings().value(QStringLiteral("view/sidebar"), true).toBool());
    layout->addWidget(m_rail, 0);

    // Centre: the tab strip above the stack of conversation panes. Hidden
    // panes stay mounted, so transcript, scroll position, draft and a running
    // turn all survive a switch.
    auto *center = new QWidget(central);
    center->setObjectName(QStringLiteral("centerColumn"));
    auto *centerLayout = new QVBoxLayout(center);
    centerLayout->setContentsMargins(0, 0, 0, 0);
    centerLayout->setSpacing(0);
    m_stack = new QStackedWidget(center);
    m_stack->setObjectName(QStringLiteral("tabStack"));
    setupTabStrip();
    centerLayout->addWidget(m_tabStrip);
    centerLayout->addWidget(m_stack, 1);
    layout->addWidget(center, 1);

    // The workspace files, beside the conversation. Read-only on purpose; the
    // agent owns writes, and it has approvals.
    m_files = new FilePane(central);
    m_files->setMinimumWidth(theme().px(280));
    m_files->setVisible(false);
    layout->addWidget(m_files, 0);

    setCentralWidget(central);

    connect(&m_fonts, &FontSettings::changed, this, [this]() {
        for (const auto &tab : qAsConst(m_tabs))
            if (tab && tab->chat)
                tab->chat->applyFontSizes(m_fonts.chatPx(), m_fonts.thinkingPx(), m_fonts.toolPx());
    });

    m_palette = new CommandPalette(this);
    connect(m_palette, &CommandPalette::actionSelected, this, &MainWindow::onPaletteAction);
    connect(m_palette, &CommandPalette::cancelled, this, [this](const QString &query) {
        const bool restore = m_slashPaletteFromComposer;
        m_slashPaletteFromComposer = false;
        if (!restore || !m_chat || query.trimmed().isEmpty()) return;
        m_chat->setComposerText(query.trimmed());
        m_chat->focusComposer();
    });
    connect(m_palette, &CommandPalette::composerMenuClosed, this, [this]() {
        if (m_chat) m_chat->setCommandMenuActive(false);
    });

    m_filePicker = new FilePicker(this);
    connect(m_filePicker, &FilePicker::pathSelected, this, &MainWindow::onPathSelected);

    m_turnTimer = new QTimer(this);
    m_turnTimer->setInterval(500);
    connect(m_turnTimer, &QTimer::timeout, this, &MainWindow::onTimerTick);

    connect(m_rail, &SessionRail::startRequested, this, &MainWindow::onSessionStarted);
    connect(m_rail, &SessionRail::stopRequested, this, &MainWindow::onStopRequested);
    connect(m_rail, &SessionRail::resumeRequested, this, &MainWindow::onResumeRequested);
    connect(m_rail, &SessionRail::chooseWorkspaceRequested, this, &MainWindow::openWorkspacePicker);
    connect(m_rail, &SessionRail::dirChanged, this, [this](const QString &dir) {
        applyWorkspace(dir, HostManager::active());
    });
}

void MainWindow::setupTabStrip() {
    Theme &t = theme();
    auto *strip = new QFrame(m_stack->parentWidget());
    strip->setObjectName(QStringLiteral("tabStrip"));
    strip->setAttribute(Qt::WA_StyledBackground);
    auto *sl = new QHBoxLayout(strip);
    sl->setContentsMargins(t.px(8), t.px(4), t.px(8), t.px(4));
    sl->setSpacing(t.px(6));

    m_tabCaption = new QLabel(tr("Sessions"), strip);
    m_tabCaption->setObjectName(QStringLiteral("tabStripCaption"));
    m_tabCaption->setProperty("role", QStringLiteral("section"));
    m_tabCaption->setContentsMargins(t.px(4), 0, t.px(10), 0);
    ui::describe(m_tabCaption, tr("Sessions"),
                 tr("Open Hermes sessions, one per tab — click a tab to switch, × to close"));
    sl->addWidget(m_tabCaption, 0, Qt::AlignVCenter);

    auto *scroll = new TabScrollArea(strip);
    scroll->setObjectName(QStringLiteral("tabScroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFixedHeight(t.px(46));
    m_tabRow = new QWidget;
    m_tabRow->setObjectName(QStringLiteral("tabRow"));
    m_tabRowLayout = new QHBoxLayout(m_tabRow);
    m_tabRowLayout->setContentsMargins(0, 0, 0, 0);
    m_tabRowLayout->setSpacing(t.px(6));
    m_tabRowLayout->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    scroll->setWidget(m_tabRow);
    m_tabScroll = scroll;
    sl->addWidget(scroll, 1);

    m_newTabBtn = new QToolButton(strip);
    m_newTabBtn->setObjectName(QStringLiteral("newTabButton"));
    m_newTabBtn->setIcon(t.icon(QStringLiteral("plus")));
    m_newTabBtn->setIconSize(QSize(t.px(16), t.px(16)));
    m_newTabBtn->setFixedSize(t.px(34), t.px(34));
    m_newTabBtn->setCursor(Qt::PointingHandCursor);
    ui::describe(m_newTabBtn, tr("New session tab"),
                 ui::withShortcut(tr("New session tab"), QKeySequence(Qt::CTRL | Qt::Key_T)));
    connect(m_newTabBtn, &QToolButton::clicked, this, [this]() { newTab(); });
    sl->addWidget(m_newTabBtn, 0, Qt::AlignVCenter);

    m_tabStrip = strip;
}

// ─── Actions, menus, toolbar, status bar ──────────────────────────────────

QAction *MainWindow::makeAction(const QString &id, const QString &text, const QString &icon,
                                const QKeySequence &shortcut, const QString &tip) {
    auto *a = new QAction(text, this);
    a->setObjectName(id);
    if (!icon.isEmpty()) {
        a->setIcon(theme().icon(icon));
        a->setProperty("themeIcon", icon);
    }
    if (!shortcut.isEmpty()) {
        a->setShortcut(shortcut);
        a->setShortcutContext(Qt::WindowShortcut);
    }
    a->setShortcutVisibleInContextMenu(true);
    ui::describe(a, tip);
    m_actions.insert(id, a);
    addAction(a);   // shortcuts work even when the menu bar is hidden
    connect(a, &QAction::triggered, this, [this, id]() { onPaletteAction(id); });
    return a;
}

void MainWindow::setupActions() {
    makeAction("app:new-session", tr("&New Session"), "message-square-plus", QKeySequence::New,
               tr("Start a new Hermes session in a new tab"));
    makeAction("app:new-tab", tr("New &Tab"), "plus", QKeySequence(Qt::CTRL | Qt::Key_T),
               tr("Open a new session in a new tab"));
    makeAction("app:close-tab", tr("&Close Tab"), "x", QKeySequence(Qt::CTRL | Qt::Key_W),
               tr("Close this session tab (asks before stopping a running response)"));
    makeAction("app:next-tab", tr("Next Tab"), "", QKeySequence(Qt::CTRL | Qt::Key_Tab),
               tr("Switch to the next session tab"));
    makeAction("app:prev-tab", tr("Previous Tab"), "", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab),
               tr("Switch to the previous session tab"));
    for (int i = 1; i <= 9; ++i) {
        makeAction(QStringLiteral("app:tab-%1").arg(i), tr("Tab %1").arg(i), "",
                   QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i - 1)),
                   tr("Switch to session tab %1").arg(i));
    }
    makeAction("app:end-session", tr("&End Session"), "circle-x", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_W),
               tr("End the current session (it stays in Recent Sessions)"));
    makeAction("app:stop", tr("&Stop Response"), "square", QKeySequence(Qt::CTRL | Qt::Key_Period),
               tr("Stop the response Hermes is writing"));
    makeAction("app:settings", tr("&Settings…"), "settings", QKeySequence(Qt::CTRL | Qt::Key_Comma),
               tr("Appearance, session options, Hermes setup and configuration"));
    makeAction("app:quit", tr("&Quit"), "power", QKeySequence(Qt::CTRL | Qt::Key_Q), tr("Quit Consiglio"));
    makeAction("app:workspace", tr("Choose &Workspace Folder…"), "folder-open", QKeySequence(Qt::CTRL | Qt::Key_O),
               tr("Pick the folder new sessions work in"));


    makeAction("app:palette", tr("&Command Palette…"), "command", QKeySequence(Qt::CTRL | Qt::Key_K),
               tr("Search every Hermes command and app action"));
    makeAction("app:command-console", tr("Command &Console…"), "square-terminal", QKeySequence(),
               tr("Send a raw / command to the chat (for commands that don’t have a Consiglio dialog yet)"));
    makeAction("app:refresh-commands", tr("Refresh Command &List"), "refresh-cw", QKeySequence(),
               tr("Re-read the command list from Hermes (after an update or new skills)"));
    makeAction("app:configure-provider", tr("Configure &Provider…"), "log-in", QKeySequence(),
               tr("Give Hermes a model: one running on this computer, or a cloud provider"));
    makeAction("app:cloud-provider", tr("Cloud Provider Setup (Terminal)…"), "square-terminal", QKeySequence(),
               tr("Run Hermes's own provider setup in a terminal (API keys and logins stay in Hermes)"));
    makeAction("app:config-backups", tr("Config &Backups…"), "history", QKeySequence(),
               tr("Hermes config backups Consiglio made; restore one to undo a change"));
    makeAction("app:configuration", tr("Hermes &Configuration…"), "sliders-horizontal", QKeySequence(),
               tr("View and change Hermes's configuration"));
    makeAction("app:check-updates", tr("Check for &Updates…"), "download", QKeySequence(),
               tr("Check whether a newer Hermes is available"));
    makeAction("app:restart", tr("&Restart Agent"), "rotate-ccw", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R),
               tr("Relaunch Hermes (picks up an update) and reopen the session"));

    auto *sidebar = makeAction("app:sidebar", tr("&Sidebar"), "panel-left", QKeySequence(Qt::CTRL | Qt::Key_B),
                               tr("Show or hide the sessions sidebar"));
    sidebar->setCheckable(true);
    sidebar->setChecked(QSettings().value(QStringLiteral("view/sidebar"), true).toBool());
    auto *files = makeAction("app:files", tr("&Files Panel"), "folder",
                             QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E),
                             tr("Show the workspace files beside the conversation"));
    files->setCheckable(true);
    files->setChecked(false);
    makeAction("app:focus-composer", tr("&Focus Message Box"), "text-cursor-input", QKeySequence(Qt::CTRL | Qt::Key_L),
               tr("Move the cursor to the message box"));
    makeAction("app:zoom-in", tr("Zoom &In"), "", QKeySequence(Qt::CTRL | Qt::Key_Equal), tr("Make the interface larger"));
    makeAction("app:zoom-out", tr("Zoom &Out"), "", QKeySequence(Qt::CTRL | Qt::Key_Minus), tr("Make the interface smaller"));
    makeAction("app:zoom-reset", tr("&Actual Size"), "", QKeySequence(Qt::CTRL | Qt::Key_0), tr("Reset the interface size"));
    auto *themeGroup = new QActionGroup(this);
    const struct { const char *id; const char *text; const char *icon; Theme::Mode mode; const char *tip; } modes[] = {
        {"app:theme-system", QT_TR_NOOP("Match &System"), "monitor", Theme::Mode::System,
         QT_TR_NOOP("Follow the desktop's light or dark setting")},
        {"app:theme-light", QT_TR_NOOP("&Light"), "sun", Theme::Mode::Light, QT_TR_NOOP("Use the light theme")},
        {"app:theme-dark", QT_TR_NOOP("&Dark"), "moon", Theme::Mode::Dark, QT_TR_NOOP("Use the dark theme")},
    };
    for (const auto &m : modes) {
        auto *a = makeAction(m.id, tr(m.text), m.icon, QKeySequence(), tr(m.tip));
        a->setCheckable(true);
        a->setChecked(theme().mode() == m.mode);
        themeGroup->addAction(a);
    }

    makeAction("app:help", tr("Hermes &Help"), "circle-help", QKeySequence(Qt::Key_F1),
               tr("Browse every command in the palette"));
    makeAction("app:docs", tr("Hermes &Documentation"), "book-open", QKeySequence(),
               tr("Open the Hermes documentation in your browser"));
    makeAction("app:shortcuts", tr("&Keyboard Shortcuts"), "keyboard", QKeySequence(Qt::CTRL | Qt::Key_Slash),
               tr("Every keyboard shortcut"));
    makeAction("app:about", tr("&About Consiglio"), "info", QKeySequence(), tr("Version and credits"));

    // Second palette shortcut (VS Code habit).
    auto *alt = new QAction(this);
    alt->setShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P));
    connect(alt, &QAction::triggered, this, [this]() { openPalette(); });
    addAction(alt);
}

void MainWindow::setupMenuBar() {
    QMenuBar *bar = menuBar();
    auto a = [this](const char *id) { return m_actions.value(QString::fromLatin1(id)); };

    QMenu *file = bar->addMenu(tr("&File"));
    file->addAction(a("app:new-session"));
    file->addAction(a("app:new-tab"));
    file->addAction(a("app:close-tab"));
    m_recentMenu = file->addMenu(theme().icon("history"), tr("&Recent Sessions"));
    m_recentMenu->setProperty("themeIcon", "history");
    m_recentMenu->setToolTipsVisible(true);
    file->addAction(a("app:workspace"));
    file->addAction(a("app:end-session"));
    file->addSeparator();
    file->addAction(a("app:settings"));
    file->addSeparator();
    file->addAction(a("app:quit"));

    m_sessionMenu = bar->addMenu(tr("&Session"));
    m_sessionMenu->setToolTipsVisible(true);
    m_sessionMenu->addAction(a("app:new-session"));
    m_sessionMenu->addAction(a("app:new-tab"));
    m_sessionMenu->addAction(a("app:close-tab"));
    m_sessionMenu->addAction(a("app:next-tab"));
    m_sessionMenu->addAction(a("app:prev-tab"));
    m_sessionMenu->addAction(a("app:stop"));
    m_sessionMenu->addAction(a("app:end-session"));


    m_hermesMenu = bar->addMenu(tr("&Hermes"));
    m_hermesMenu->setToolTipsVisible(true);

    QMenu *view = bar->addMenu(tr("&View"));
    view->addAction(a("app:palette"));
    view->addAction(a("app:sidebar"));
    view->addAction(a("app:files"));
    view->addAction(a("app:focus-composer"));
    view->addSeparator();
    QMenu *themeMenu = view->addMenu(theme().icon("palette"), tr("&Theme"));
    themeMenu->setProperty("themeIcon", "palette");
    themeMenu->addAction(a("app:theme-system"));
    themeMenu->addAction(a("app:theme-light"));
    themeMenu->addAction(a("app:theme-dark"));
    view->addAction(a("app:zoom-in"));
    view->addAction(a("app:zoom-out"));
    view->addAction(a("app:zoom-reset"));

    QMenu *help = bar->addMenu(tr("H&elp"));
    help->addAction(a("app:help"));
    help->addAction(a("app:docs"));
    help->addAction(a("app:shortcuts"));
    help->addSeparator();
    help->addAction(a("app:about"));
    for (QMenu *m : {file, view, help, themeMenu}) m->setToolTipsVisible(true);
}

void MainWindow::setupToolbar() {
    Theme &t = theme();
    m_toolbar = new QToolBar(tr("Main Toolbar"), this);
    m_toolbar->setObjectName(QStringLiteral("mainToolbar"));
    m_toolbar->setMovable(false);
    m_toolbar->setFloatable(false);
    m_toolbar->setContextMenuPolicy(Qt::PreventContextMenu);
    m_toolbar->setIconSize(QSize(t.px(16), t.px(16)));
    m_toolbar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    addToolBar(Qt::TopToolBarArea, m_toolbar);

    m_toolbar->addAction(m_actions.value("app:sidebar"));
    m_toolbar->addAction(m_actions.value("app:new-session"));
    m_toolbar->addSeparator();


    // Config option pickers are inserted before this anchor.
    auto *spacer = new QWidget(m_toolbar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_configAnchor = m_toolbar->addWidget(spacer);

    m_toolbar->addAction(m_actions.value("app:palette"));
    if (QAction *paletteAction = m_actions.value("app:palette")) {
        // The toolbar shows "Commands" while menus keep "Command Palette…".
        // Put the label on the action's iconText so Qt's QToolButton re-sync
        // (which happens whenever a theme restyle re-icons the action) keeps
        // the same label instead of reverting to the menu text.
        paletteAction->setIconText(tr("Commands"));
    }
    if (auto *b = qobject_cast<QToolButton *>(m_toolbar->widgetForAction(m_actions.value("app:palette")))) {
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setText(tr("Commands"));
    }
    m_toolbar->addAction(m_actions.value("app:settings"));
}

void MainWindow::setupStatusBar() {
    QStatusBar *bar = statusBar();
    bar->setSizeGripEnabled(false);
    m_stateDot = new ui::StatusDot(bar);
    m_stateLabel = new ui::ElidedLabel(bar, Qt::ElideRight);
    m_stateLabel->setObjectName(QStringLiteral("statusState"));
    auto *left = new QWidget(bar);
    auto *ll = new QHBoxLayout(left);
    ll->setContentsMargins(theme().px(6), 0, 0, 0);
    ll->setSpacing(theme().px(2));
    ll->addWidget(m_stateDot);
    ll->addWidget(m_stateLabel);
    if (AppSandbox::isActive()) {
        m_sandboxBadge = new QLabel(tr("Sandbox"), bar);
        m_sandboxBadge->setObjectName(QStringLiteral("statusSandbox"));
        m_sandboxBadge->setToolTip(tr("Test mode: Consiglio settings and Hermes data are in %1.\n"
                                      "Your ~/.hermes and usual settings are not being used.")
                                       .arg(AppSandbox::root()));
        ui::describe(m_sandboxBadge, tr("Sandbox"),
                     tr("Isolated test environment; the real Hermes home is not in use"));
        ll->addSpacing(theme().px(8));
        ll->addWidget(m_sandboxBadge);
    }
    bar->addWidget(left, 1);

    m_modelLabel = new ui::ElidedLabel(bar, Qt::ElideMiddle);
    m_modelLabel->setObjectName(QStringLiteral("statusModel"));
    m_modelLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    m_modelLabel->setMaximumWidth(theme().px(320));
    ui::describe(m_modelLabel, tr("Model"));
    m_contextLabel = new QLabel(bar);
    m_contextLabel->setObjectName(QStringLiteral("statusContext"));
    m_contextBar = new QProgressBar(bar);
    m_contextBar->setObjectName(QStringLiteral("contextBar"));
    m_contextBar->setFixedWidth(theme().px(72));
    m_contextBar->setRange(0, 100);
    m_contextBar->setTextVisible(false);
    ui::describe(m_contextBar, tr("Context window used"));
    // The trend sits beside the bar: the bar says where you are now, the line
    // says how you got there. Numbers live in the tooltip.
    m_contextSpark = new ui::Sparkline(bar);
    m_contextSpark->setObjectName(QStringLiteral("contextSpark"));
    m_contextSpark->setFixedSize(theme().px(72), theme().px(16));
    m_contextSpark->setFixedRange(0.0, 100.0);
    m_contextSpark->setToolTip(tr("Context use across this session"));
    ui::describe(m_contextSpark, tr("Context trend"), tr("Context window use over this session"));
    m_timerLabel = new QLabel(QStringLiteral("0:00"), bar);
    m_timerLabel->setObjectName(QStringLiteral("statusTimer"));
    ui::describe(m_timerLabel, tr("Duration of the last response"));
    m_tokensLabel = new QLabel(bar);
    m_tokensLabel->setObjectName(QStringLiteral("statusTokens"));
    ui::describe(m_tokensLabel, tr("Tokens in ↑ and out ↓ for the last response"));
    bar->addPermanentWidget(m_modelLabel);
    bar->addPermanentWidget(m_contextLabel);
    bar->addPermanentWidget(m_contextSpark);
    bar->addPermanentWidget(m_contextBar);
    bar->addPermanentWidget(m_timerLabel);
    bar->addPermanentWidget(m_tokensLabel);
    m_contextLabel->hide();
    m_contextBar->hide();
    m_contextSpark->hide();
}

// ─── Session tabs ─────────────────────────────────────────────────────────

std::shared_ptr<MainWindow::Tab> MainWindow::activeTabShared() const {
    if (m_activeTab < 0 || m_activeTab >= m_tabs.size()) return {};
    return m_tabs.at(m_activeTab);
}

MainWindow::Tab *MainWindow::activeTab() const {
    const auto t = activeTabShared();
    return t.get();
}

std::shared_ptr<MainWindow::Tab> MainWindow::tabAt(int index) const {
    if (index < 0 || index >= m_tabs.size()) return {};
    return m_tabs.at(index);
}

int MainWindow::indexOfTab(const Tab *tab) const {
    for (int i = 0; i < m_tabs.size(); ++i)
        if (m_tabs.at(i).get() == tab) return i;
    return -1;
}

std::shared_ptr<MainWindow::Tab> MainWindow::findTabByClient(AcpClient *client) const {
    for (const auto &tab : m_tabs)
        if (tab && tab->client == client) return tab;
    return {};
}

bool MainWindow::isActiveTab(const Tab *tab) const {
    return tab && m_activeTab >= 0 && m_activeTab < m_tabs.size()
        && m_tabs.at(m_activeTab).get() == tab;
}

QString MainWindow::tabTitle(int index) const {
    const auto t = tabAt(index);
    if (!t) return {};
    return t->title.isEmpty() ? tr("New session") : t->title;
}

QString MainWindow::tabStatus(int index) const {
    const auto t = tabAt(index);
    return t ? tabDotState(t.get()) : QString();
}

bool MainWindow::tabRestoring(int index) const {
    const auto t = tabAt(index);
    return t && (t->lazy || t->restoring);
}

AcpClient *MainWindow::tabClient(int index) const {
    const auto t = tabAt(index);
    return t ? t->client : nullptr;
}

ChatPane *MainWindow::tabChat(int index) const {
    const auto t = tabAt(index);
    return t ? t->chat : nullptr;
}

QWidget *MainWindow::tabButton(int index) const {
    const auto t = tabAt(index);
    return t ? t->button.data() : nullptr;
}

QString MainWindow::tabDotState(const Tab *tab) const {
    if (!tab) return QStringLiteral("off");
    if (tab->lazy) return QStringLiteral("off");
    if (tab->approvals > 0) return QStringLiteral("warn");
    switch (tab->conn) {
    case Conn::Failed: return QStringLiteral("error");
    case Conn::Connecting: return QStringLiteral("busy");
    case Conn::Reconnecting: return QStringLiteral("warn");
    case Conn::Connected:
        if (tab->busy || tab->opening) return QStringLiteral("busy");
        if (tab->error) return QStringLiteral("error");
        if (tab->active && tab->noProvider) return QStringLiteral("warn");
        return QStringLiteral("ok");
    }
    return QStringLiteral("off");
}

void MainWindow::updateTabChrome(Tab *tab) {
    if (!tab || !tab->alive) return;
    const QString title = tab->title.isEmpty() ? tr("New session") : tab->title;
    const QString dot = tabDotState(tab);
    // The dot's own label is deliberately plain: Working / Needs approval / Idle.
    QString dotText;
    if (tab->lazy) dotText = tr("Restores when selected");
    else if (tab->approvals > 0) dotText = tr("Needs approval");
    else if (tab->error)
        dotText = tab->errorMessage.isEmpty()
            ? tr("Error") : tr("Error — %1").arg(tab->errorMessage.simplified().left(80));
    else if (tab->conn == Conn::Failed) dotText = tr("Not connected");
    else if (tab->conn == Conn::Connecting || tab->busy || tab->opening) dotText = tr("Working");
    else if (tab->conn == Conn::Reconnecting) dotText = tr("Reconnecting");
    else if (tab->active && tab->noProvider) dotText = tr("No model");
    else dotText = tr("Idle");

    if (auto *d = qobject_cast<ui::StatusDot *>(tab->dot.data())) {
        d->setState(dot);
        ui::describe(d, tr("Status: %1").arg(dotText), tr("Status: %1").arg(dotText));
    }
    QString oldTitle;
    if (auto *el = qobject_cast<ui::ElidedLabel *>(tab->label.data())) {
        oldTitle = el->fullText();
        el->setFullText(title);
    }
    if (auto *frame = tab->button.data()) {
        const bool active = isActiveTab(tab);
        if (frame->property("active").toBool() != active) {
            frame->setProperty("active", active);
            frame->style()->unpolish(frame);
            frame->style()->polish(frame);
            frame->update();
        }
        const QString where = tab->cwd.isEmpty() ? QString() : QDir::toNativeSeparators(tab->cwd);
        const QString summary = where.isEmpty()
            ? tr("Open session: %1 — click to switch, × to close").arg(title)
            : tr("Open session: %1 · %2 — click to switch, × to close").arg(title, where);
        QString tip = summary + QLatin1Char('\n') + tr("Status: %1").arg(dotText);
        if (tab->client && !tab->client->sessionId().isEmpty())
            tip += QLatin1Char('\n') + tr("Session %1").arg(tab->client->sessionId());
        ui::describe(frame, tr("Open session: %1").arg(title), tip);
        if (auto *closeBtn = frame->findChild<QToolButton *>(QStringLiteral("tabClose")))
            ui::describe(closeBtn, tr("Close session: %1").arg(title),
                         ui::withShortcut(tr("Close this session tab"), QKeySequence(Qt::CTRL | Qt::Key_W)));
        // A title change can grow/shrink the active tab button; keep it on-screen.
        if (oldTitle != title && active) revealActiveTab();
    }
}

void MainWindow::updateAllTabChromes() {
    for (const auto &tab : qAsConst(m_tabs)) updateTabChrome(tab.get());
}

void MainWindow::saveActiveTabState() {
    auto *t = activeTab();
    if (!t || !m_chat) return;
    t->conn = m_conn;
    t->connError = m_connError;
    t->busy = m_busy;
    t->active = m_active;
    t->opening = m_opening;
    t->error = m_turnError;
    t->errorMessage = m_turnErrorText;
    t->cwd = m_cwd;
    t->title = m_sessionTitle;
    t->lastCommand = m_lastCommand;
    t->pendingPrompt = m_pendingPrompt;
    t->pendingDisplay = m_pendingDisplay;
    t->pendingTitle = m_pendingTitle;
    t->streamedChars = m_streamedChars;
    t->turnStartMs = m_turnStartMs;
    t->noProvider = m_noProvider;
    t->providerProblem = m_providerProblem;
    t->providerProblemAction = m_providerProblemAction;
    t->turnLogOffset = m_turnLogOffset;
    if (m_tokensLabel) {
        t->tokensText = m_tokensLabel->text();
        t->tokensTip = m_tokensLabel->toolTip();
    }
    if (m_timerLabel) t->timerText = m_timerLabel->text();
    if (m_client) {
        t->contextUsed = m_client->contextUsed();
        t->contextSize = m_client->contextSize();
    }
}

void MainWindow::syncActiveTab() {
    if (!m_chat || m_activeTab < 0) return;
    saveActiveTabState();
    if (auto *t = activeTab()) updateTabChrome(t);
}

void MainWindow::loadTabState(Tab *tab) {
    if (!tab) return;
    m_conn = tab->conn;
    m_connError = tab->connError;
    m_busy = tab->busy;
    m_active = tab->active;
    m_opening = tab->opening;
    m_turnError = tab->error;
    m_turnErrorText = tab->errorMessage;
    m_cwd = tab->cwd.isEmpty() ? QSettings().value(QStringLiteral("session/workspace")).toString() : tab->cwd;
    if (!m_cwd.isEmpty() && !QDir(m_cwd).exists()) m_cwd.clear();
    if (m_chat) m_chat->setMediaBaseDir(m_cwd);
    m_sessionTitle = tab->title;
    m_lastCommand = tab->lastCommand;
    m_pendingPrompt = tab->pendingPrompt;
    m_pendingDisplay = tab->pendingDisplay;
    m_pendingTitle = tab->pendingTitle;
    m_streamedChars = tab->streamedChars;
    m_turnStartMs = tab->turnStartMs;
    m_noProvider = tab->noProvider;
    m_providerProblem = tab->providerProblem;
    m_providerProblemAction = tab->providerProblemAction;
    m_turnLogOffset = tab->turnLogOffset;
    if (m_tokensLabel) {
        m_tokensLabel->setText(tab->tokensText);
        m_tokensLabel->setToolTip(tab->tokensTip);
    }
    if (m_timerLabel) {
        if (m_busy && m_turnStartMs > 0) {
            const qint64 elapsed = (QDateTime::currentMSecsSinceEpoch() - m_turnStartMs) / 1000;
            m_timerLabel->setText(QStringLiteral("%1:%2").arg(elapsed / 60).arg(elapsed % 60, 2, 10, QLatin1Char('0')));
        } else {
            m_timerLabel->setText(tab->timerText.isEmpty() ? QStringLiteral("0:00") : tab->timerText);
        }
    }
}

std::shared_ptr<MainWindow::Tab> MainWindow::createTab(const QString &dir) {
    Theme &t = theme();
    auto tab = std::make_shared<Tab>();
    tab->cwd = dir;
    tab->conn = Conn::Connecting;
    tab->chat = new ChatPane(m_stack->parentWidget());
    tab->chat->applyFontSizes(m_fonts.chatPx(), m_fonts.thinkingPx(), m_fonts.toolPx());
    tab->chat->setMediaBaseDir(dir.isEmpty() ? QDir::currentPath() : dir);
    m_stack->addWidget(tab->chat);
    tab->client = new AcpClient(this);
    tab->client->setAutoRestart(QSettings().value(QStringLiteral("hermes/autoRestart"), true).toBool());
    m_tabs.append(tab);
    wireChat(tab);
    wireClient(tab);
    addTabButton(tab);
    updateTabChrome(tab.get());
    emit tabCountChanged(m_tabs.size());
    Q_UNUSED(t);
    return tab;
}

void MainWindow::addTabButton(const std::shared_ptr<Tab> &tab) {
    Theme &t = theme();
    auto *frame = new TabFrame(m_tabRow);
    auto *l = new QHBoxLayout(frame);
    l->setContentsMargins(t.px(10), t.px(4), t.px(4), t.px(4));
    l->setSpacing(t.px(6));

    auto *dot = new ui::StatusDot(frame);
    dot->setFixedSize(t.px(12), t.px(12));
    l->addWidget(dot, 0, Qt::AlignVCenter);

    auto *label = new ui::ElidedLabel(frame);
    label->setObjectName(QStringLiteral("tabTitle"));
    label->setProperty("role", QStringLiteral("tabTitle"));
    QFont f = label->font();
    f.setPixelSize(t.px(15));
    f.setWeight(QFont::Medium);
    label->setFont(f);
    label->setMinimumWidth(t.px(64));
    label->setMaximumWidth(t.px(190));
    l->addWidget(label, 1, Qt::AlignVCenter);

    auto *closeBtn = new QToolButton(frame);
    closeBtn->setObjectName(QStringLiteral("tabClose"));
    closeBtn->setIcon(t.icon(QStringLiteral("x")));
    closeBtn->setIconSize(QSize(t.px(14), t.px(14)));
    closeBtn->setFixedSize(t.px(30), t.px(30));   // 28px+ hit target for old eyes
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setAutoRaise(true);
    l->addWidget(closeBtn, 0, Qt::AlignVCenter);

    frame->setMinimumWidth(t.px(120));
    frame->setMaximumWidth(t.px(260));
    frame->onActivate = [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
    };
    frame->onCloseRequested = [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) closeTab(i);
    };
    connect(closeBtn, &QToolButton::clicked, this, [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) closeTab(i);
    });
    frame->onContextMenu = [this, tab](const QPoint &pos) { showTabMenu(tab, pos); };
    frame->onRename = [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) renameTab(i);
    };

    tab->button = frame;
    tab->dot = dot;
    tab->label = label;
    m_tabRowLayout->addWidget(frame, 0, Qt::AlignVCenter);
    m_tabRow->adjustSize();
}

QMenu *MainWindow::createTabMenu(int index) {
    const auto tab = tabAt(index);
    if (!tab) return nullptr;
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("tabContextMenu"));
    menu->setToolTipsVisible(true);
    QAction *rename = menu->addAction(theme().icon(QStringLiteral("pencil")), tr("Rename…"));
    ui::describe(rename, tr("Rename this Hermes session (double-click the tab)"));
    connect(rename, &QAction::triggered, this, [this, index]() { renameTab(index); });
    menu->addSeparator();
    QAction *close = menu->addAction(theme().icon(QStringLiteral("x")), tr("Close Tab"));
    ui::describe(close, ui::withShortcut(tr("Close this tab"), QKeySequence(Qt::CTRL | Qt::Key_W)));
    QAction *others = menu->addAction(tr("Close Other Tabs"));
    QAction *all = menu->addAction(tr("Close All Tabs"));
    connect(close, &QAction::triggered, this, [this, index]() { closeTab(index); });
    connect(others, &QAction::triggered, this, [this, index]() {
        for (int i = m_tabs.size() - 1; i >= 0; --i)
            if (i != index) closeTab(i);
    });
    connect(all, &QAction::triggered, this, [this]() {
        for (int i = m_tabs.size() - 1; i >= 0; --i) closeTab(i);
    });
    return menu;
}

void MainWindow::renameTab(int index) {
    if (index < 0 || index >= m_tabs.size()) return;
    if (index != m_activeTab) activateTab(index);
    if (m_conn != Conn::Connected) {
        showToast(tr("Hermes isn't connected yet."));
        return;
    }
    // The real /title command UI, prefilled with this tab's current title.
    triggerCommand(QStringLiteral("title"));
}

void MainWindow::showTabMenu(const std::shared_ptr<Tab> &tab, const QPoint &globalPos) {
    if (!tab) return;
    const int index = indexOfTab(tab.get());
    if (index < 0) return;
    QScopedPointer<QMenu> menu(createTabMenu(index));
    if (!menu) return;
    menu->exec(globalPos);
}

// ─── Persisted tabs ───────────────────────────────────────────────────────
// Remember open session ids in order and which one was active. An empty
// "New session" tab has no Hermes session id and is never persisted.

void MainWindow::persistTabs() {
    if (m_restoring) return;
    QSettings s;
    QStringList ids, cwds, titles;
    int activeSaved = -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        const auto &t = m_tabs.at(i);
        if (!t || !t->alive) continue;
        // A lazy restored placeholder has no live session id yet: persist its
        // saved id so closing/restarting before selecting it keeps it.
        QString id;
        if (t->client && !t->client->sessionId().isEmpty()) id = t->client->sessionId();
        else if (!t->restoreId.isEmpty()) id = t->restoreId;
        if (id.isEmpty()) continue;
        if (i == m_activeTab) activeSaved = ids.size();
        ids << id;
        QString dir = t->cwd;
        if (dir.isEmpty() && t->client) dir = t->client->sessionCwd();
        cwds << dir;
        QString title = t->title;
        if (i == m_activeTab && !m_sessionTitle.isEmpty()) title = m_sessionTitle;
        titles << title;
    }
    if (ids.isEmpty()) {
        s.remove(QStringLiteral("tabs/open"));
        s.remove(QStringLiteral("tabs/cwds"));
        s.remove(QStringLiteral("tabs/titles"));
        s.setValue(QStringLiteral("tabs/active"), -1);
        return;
    }
    s.setValue(QStringLiteral("tabs/open"), ids);
    s.setValue(QStringLiteral("tabs/cwds"), cwds);
    s.setValue(QStringLiteral("tabs/titles"), titles);
    s.setValue(QStringLiteral("tabs/active"), activeSaved);
}

void MainWindow::clearPersistedTabs() {
    QSettings s;
    s.remove(QStringLiteral("tabs/open"));
    s.remove(QStringLiteral("tabs/cwds"));
    s.remove(QStringLiteral("tabs/titles"));
    s.setValue(QStringLiteral("tabs/active"), -1);
}

QList<MainWindow::RestoreEntry> MainWindow::readRestoreEntries(int *activeIndex) const {
    QList<RestoreEntry> out;
    if (activeIndex) *activeIndex = 0;
    QSettings s;
    const QStringList ids = s.value(QStringLiteral("tabs/open")).toStringList();
    if (ids.isEmpty()) return out;
    const QStringList cwds = s.value(QStringLiteral("tabs/cwds")).toStringList();
    const QStringList titles = s.value(QStringLiteral("tabs/titles")).toStringList();
    const int active = s.value(QStringLiteral("tabs/active"), -1).toInt();
    const QString ws = QSettings().value(QStringLiteral("session/workspace")).toString();
    const QString fallbackDir = (!ws.isEmpty() && QDir(ws).exists()) ? ws : QDir::homePath();
    QString activeId;
    for (int i = 0; i < ids.size(); ++i) {
        const QString id = ids.at(i).trimmed();
        if (id.isEmpty()) continue;
        bool duplicate = false;
        for (const auto &e : qAsConst(out))
            if (e.id == id) duplicate = true;
        if (duplicate) continue;
        QString dir = i < cwds.size() ? cwds.at(i) : QString();
        if (dir.isEmpty() || !QDir(dir).exists()) dir = fallbackDir;
        const QString title = i < titles.size() ? titles.at(i) : QString();
        if (i == active) activeId = id;
        out.append(RestoreEntry{id, dir, title});
    }
    if (activeIndex) {
        int idx = 0;
        if (!activeId.isEmpty()) {
            for (int i = 0; i < out.size(); ++i)
                if (out.at(i).id == activeId) { idx = i; break; }
        }
        *activeIndex = idx;
    }
    return out;
}

void MainWindow::maybeRestoreTabs() {
    if (m_restoreDone) return;
    m_restoreDone = true;
    if (m_conn != Conn::Connected) return;
    if (!m_client || m_client->canResumeSessions()) return;
    // The agent can't re-open saved sessions: drop the placeholders and leave
    // one clean tab, as the old eager restore failed to do.
    bool anyRestored = false;
    for (const auto &t : qAsConst(m_tabs))
        if (t && (t->restoring || t->lazy)) { anyRestored = true; break; }
    if (anyRestored) collapseRestoredTabs();
}

void MainWindow::collapseRestoredTabs() {
    const int keep = qBound(0, m_activeTab, m_tabs.size() - 1);
    const auto active = m_tabs.value(keep);
    for (int i = m_tabs.size() - 1; i >= 0; --i) {
        if (i == keep) continue;
        auto tab = m_tabs.at(i);
        closeTabCleanup(tab);
        m_tabs.removeAt(i);
    }
    m_activeTab = 0;
    if (active) {
        active->lazy = false;
        active->pendingOpen = 0;
        active->pendingResumeId.clear();
        active->pendingCwd.clear();
        if (active->chat) active->chat->cancelRestoreReplay();
        m_client = active->client;
        m_chat = active->chat;
        if (m_stack) m_stack->setCurrentWidget(m_chat);
        resetTabToPristine(active);
    }
    emit tabCountChanged(m_tabs.size());
    updateAllTabChromes();
    updateUiState();
    revealActiveTab();
    persistTabs();
}

void MainWindow::activateLazyTab(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->lazy) return;
    tab->lazy = false;
    tab->conn = Conn::Connecting;
    tab->connError.clear();
    tab->opening = true;
    // Keep the saved title/restore metadata: onTabConnected resumes the saved
    // session once this tab's agent finishes its handshake.
    if (tab->chat) tab->chat->setComposerEnabled(false, tr("Restoring saved session…"));
    updateTabChrome(tab.get());
    startTabClient(tab);
}

void MainWindow::handleRestoreSuccess(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->restoring) return;
    tab->restoring = false;
    tab->lazy = false;
    tab->opening = false;
    tab->restoreId.clear();
    updateTabChrome(tab.get());
    persistTabs();
}

void MainWindow::resetTabToPristine(const std::shared_ptr<Tab> &tab) {
    if (!tab) return;
    tab->opening = false;
    tab->active = false;
    tab->busy = false;
    tab->title.clear();
    tab->restoreId.clear();
    tab->resumeTitle.clear();
    tab->restoring = false;
    tab->everOpened = false;
    tab->pendingOpen = 0;
    tab->pendingResumeId.clear();
    tab->pendingCwd.clear();
    tab->pendingPrompt.clear();
    tab->pendingTitle.clear();
    tab->noProvider = false;
    tab->error = false;
    tab->errorMessage.clear();
    QString ws = QSettings().value(QStringLiteral("session/workspace")).toString();
    if (ws.isEmpty() || !QDir(ws).exists()) ws = QDir::homePath();
    tab->cwd = ws;
    tab->conn = (tab->client && tab->client->isConnected()) ? Conn::Connected : Conn::Failed;
    tab->connError.clear();
    if (tab->chat) {
        tab->chat->clearConversation();
        tab->chat->hideBanner();
        tab->chat->setComposerEnabled(true, tr("Message Hermes…   / for commands"));
    }
    if (isActiveTab(tab.get())) {
        m_sessionTitle.clear();
        m_conn = tab->conn;
        m_connError.clear();
        loadTabState(tab.get());
        updateUiState();
    }
    updateTabChrome(tab.get());
}

void MainWindow::handleRestoreFailure(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->restoring) return;
    if (tab->chat) tab->chat->cancelRestoreReplay();
    ++m_restoreDropped;
    const int idx = indexOfTab(tab.get());
    tab->restoring = false;
    tab->lazy = false;
    tab->opening = false;
    if (m_tabs.size() > 1 && idx >= 0) {
        // Drop the dead saved tab; closeTab activates a neighbour (which may
        // itself be a lazy placeholder waiting to restore).
        closeTab(idx);
    } else {
        resetTabToPristine(tab);
    }
    if (m_restoreDropped > 0) {
        showToast(tr("%n saved session(s) were no longer available.", nullptr, m_restoreDropped), 6000);
        m_restoreDropped = 0;
    }
}

bool MainWindow::isPristine(const Tab *tab) const {
    if (!tab || !tab->alive || tab->everOpened || tab->busy || tab->opening || tab->active) return false;
    if (tab->pendingOpen != 0 || !tab->title.isEmpty()) return false;
    if (tab->chat && (tab->chat->hasConversation() || !tab->chat->composerText().trimmed().isEmpty())) return false;
    if (tab->client && (tab->client->isReady() || tab->client->isBusy())) return false;
    return true;
}

// Scroll the tab strip so the active tab button is fully inside the viewport.
// The strip has a hidden horizontal scrollbar; the wheel and this auto-reveal
// are the only ways it moves.
void MainWindow::ensureActiveTabVisible() {
    if (!m_tabRow || !m_tabScroll || m_activeTab < 0 || m_activeTab >= m_tabs.size()) return;
    const auto tab = m_tabs.at(m_activeTab);
    if (!tab || !tab->button) return;
    QWidget *btn = tab->button.data();
    QWidget *vp = m_tabScroll->viewport();
    if (!vp || vp->width() <= 0 || !btn->isVisible()) return;
    QScrollBar *sb = m_tabScroll->horizontalScrollBar();
    if (!sb) return;
    const QRect r(btn->mapTo(m_tabRow, QPoint(0, 0)), btn->size());
    const int vpW = vp->width();
    const int cur = sb->value();
    int target = cur;
    if (r.width() >= vpW) target = r.left();
    else if (r.left() < cur) target = r.left();
    else if (r.right() > cur + vpW - 1) target = r.right() - vpW + 1;
    target = qBound(sb->minimum(), target, sb->maximum());
    if (target != cur) sb->setValue(target);
}

void MainWindow::revealActiveTab() {
    ensureActiveTabVisible();
    // Layout of a just-added/resized tab can settle after this event; follow up.
    QTimer::singleShot(0, this, [this]() { ensureActiveTabVisible(); });
}

void MainWindow::activateTab(int index) {
    if (index < 0 || index >= m_tabs.size()) return;
    if (index == m_activeTab) {
        revealActiveTab();
        return;
    }
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size()) {
        saveActiveTabState();
        if (auto *old = m_tabs.at(m_activeTab).get()) updateTabChrome(old);
    }
    // Command dialogs are bound to the active session; close the ones that
    // hold it rather than letting them talk to the wrong client.
    if (m_commandUi) {
        if (m_commandUi->isVisible()) m_commandUi->reject();
        m_commandUi.clear();
    }
    m_commandUiWait = CommandUiWait::None;
    m_commandUiQuietTokens.clear();
    m_discoveryQuietTokens.clear();
    m_discoveryPages = 0;
    m_pendingQuietLines.clear();
    m_pendingConfigId.clear();
    m_pendingPersistLine.clear();
    m_pendingPersistAsHermesDefault = false;
    m_pendingPersistValue.clear();
    m_pendingKeepOpen = false;
    if (m_forkDialog) {
        m_forkDialog.clear();
        m_forkTitle.clear();
        m_forkStay = false;
    }
    if (m_settings) {
        m_settings->close();
        m_settings.clear();
    }
    if (m_stallTimer) m_stallTimer->stop();

    m_activeTab = index;
    auto tab = m_tabs.at(index);
    m_client = tab->client;
    m_chat = tab->chat;
    if (m_stack) m_stack->setCurrentWidget(m_chat);
    if (tab->lazy) activateLazyTab(tab);
    loadTabState(tab.get());

    if (m_turnTimer) {
        if (m_busy && m_turnStartMs > 0) m_turnTimer->start();
        else m_turnTimer->stop();
    }
    if (m_rail) {
        m_rail->setSessionActive(m_active && m_client && m_client->isReady(),
                                 m_sessionTitle.isEmpty() ? tr("New session") : m_sessionTitle,
                                 m_cwd, m_client ? m_client->sessionId() : QString());
    }
    rebuildConfigCombos();
    updateContextTrend();
    if (tab->contextSize > 0) updateContextDisplay(tab->contextUsed, tab->contextSize);
    else clearContextDisplay();
    updateUiState();
    if (m_rail) m_rail->setConnected(m_conn == Conn::Connected);
    refreshSessionList();
    updateAllTabChromes();
    revealActiveTab();
    updateComposerCommandMenu();
    emit activeTabChanged(index);
    persistTabs();
}

void MainWindow::startTabClient(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->client) return;
    bool ok = false;
    if (!m_remoteDest.isEmpty()) {
        tab->client->setRemote(m_remoteDest, m_remoteOpts, m_remoteExe);
        ok = tab->client->launch();
    } else {
        tab->client->clearRemote();
        ok = tab->client->launch(m_launchExe);
    }
    if (!ok) {
        tab->conn = Conn::Failed;
        tab->connError = m_remoteDest.isEmpty() ? tr("Couldn't start Hermes.")
                                               : tr("Couldn't start Hermes on %1.").arg(m_remoteDest);
        tab->opening = false;
        if (isActiveTab(tab.get())) {
            m_conn = Conn::Failed;
            m_connError = tab->connError;
            m_opening = false;
            updateUiState();
        } else {
            updateTabChrome(tab.get());
        }
    }
}

void MainWindow::wireChat(const std::shared_ptr<Tab> &tab) {
    ChatPane *ch = tab->chat;
    connect(ch, &ChatPane::promptSubmitted, this, [this, tab](const QString &text) {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        onPromptSubmitted(text);
    });
    connect(ch, &ChatPane::slashCommandRequested, this, [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        updateComposerCommandMenu();
    });
    connect(ch, &ChatPane::composerTextChanged, this, [this, tab](const QString &) {
        if (isActiveTab(tab.get())) updateComposerCommandMenu();
    });
    connect(ch, &ChatPane::commandMenuNavigate, this, [this, tab](int delta) {
        if (isActiveTab(tab.get()) && m_palette && m_palette->isOpen() && m_palette->composerMode())
            m_palette->stepSelection(delta);
    });
    connect(ch, &ChatPane::commandMenuTrigger, this, [this, tab]() {
        if (isActiveTab(tab.get()) && m_palette && m_palette->isOpen() && m_palette->composerMode())
            m_palette->triggerCurrent();
    });
    connect(ch, &ChatPane::commandMenuDismissed, this, [this, tab]() {
        if (isActiveTab(tab.get()) && m_palette && m_palette->isOpen() && m_palette->composerMode())
            m_palette->closeOverlay();
    });
    connect(ch, &ChatPane::commandsButtonClicked, this, [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        openPalette();
    });
    connect(ch, &ChatPane::filePathRequested, this, [this, tab](int column, bool relative) {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        onFilePathRequested(column, relative);
    });
    connect(ch, &ChatPane::stopRequested, this, [this, tab]() {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        if (m_busy && m_client) m_client->cancelTurn();
    });
    connect(ch, &ChatPane::quickActionTriggered, this, [this, tab](const QString &id) {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        if (id.startsWith(QLatin1Char('/'))) triggerCommand(id.mid(1));
        else onPaletteAction(id);
    });
    connect(ch, &ChatPane::bannerActionTriggered, this, [this, tab](const QString &id) {
        const int i = indexOfTab(tab.get());
        if (i >= 0) activateTab(i);
        onPaletteAction(id);
    });
}

void MainWindow::wireClient(const std::shared_ptr<Tab> &tab) {
    AcpClient *c = tab->client;
    auto alive = [tab]() { return tab && tab->alive && tab->client; };
    auto active = [this, tab]() { return isActiveTab(tab.get()); };

    connect(c, &AcpClient::connected, this, [this, tab, alive]() {
        if (alive()) onTabConnected(tab);
    });
    connect(c, &AcpClient::sessionsListed, this, [this, tab, alive, active](QList<AcpClient::SessionInfo> sessions) {
        if (alive() && active()) onSessionsListed(sessions);
    });
    connect(c, &AcpClient::ready, this, [this, tab, alive, active]() {
        if (!alive()) return;
        if (active()) onReady();
        else onTabReady(tab);
    });
    connect(c, &AcpClient::errorOccurred, this, [this, tab, alive, active](const QString &message) {
        if (!alive()) return;
        if (active()) onError(message);
        else onTabError(tab, message);
    });
    connect(c, &AcpClient::messageChunk, this, [this, tab, alive, active](const QString &text) {
        if (!alive()) return;
        if (tab->chat && tab->chat->isRestoringReplay()) {
            tab->chat->appendRestoreReplayAgentChunk(text);
            return;
        }
        if (active()) onMessageChunk(text);
        else onTabMessageChunk(tab, text);
    });
    connect(c, &AcpClient::messageImage, this, [this, tab, alive](const QByteArray &data, const QString &mime) {
        if (!alive() || !tab->chat) return;
        if (tab->chat->isRestoringReplay()) tab->chat->appendRestoreReplayAgentImage(data, mime);
        else tab->chat->appendAgentImage(data, mime);
    });
    connect(c, &AcpClient::toolCallImage, this, [this, tab, alive](const QString &id, const QByteArray &data, const QString &mime) {
        if (!alive() || !tab->chat) return;
        if (tab->chat->isRestoringReplay()) tab->chat->appendRestoreReplayToolImage(id, data, mime);
        else tab->chat->appendToolImage(id, data, mime);
    });
    connect(c, &AcpClient::thoughtChunk, this, [this, tab, alive, active](const QString &text) {
        if (!alive()) return;
        if (tab->chat && tab->chat->isRestoringReplay()) {
            tab->chat->appendRestoreReplayThoughtChunk(text);
            return;
        }
        if (active()) onThoughtChunk(text);
        else if (tab->chat) tab->chat->appendThoughtChunk(text);
    });
    connect(c, &AcpClient::toolCallStarted, this, [this, tab, alive, active](const QString &id, const QString &title, const QString &kind) {
        if (!alive()) return;
        if (tab->chat && tab->chat->isRestoringReplay()) {
            tab->chat->appendRestoreReplayToolCallStarted(id, title, kind);
            return;
        }
        if (active()) onToolCallStarted(id, title, kind);
        else onTabToolCallStarted(tab, id, title, kind);
    });
    connect(c, &AcpClient::toolCallUpdated, this, [this, tab, alive, active](const QString &id, const QString &status, const QString &output) {
        if (!alive()) return;
        if (tab->chat && tab->chat->isRestoringReplay()) {
            tab->chat->appendRestoreReplayToolCallUpdated(id, status, output);
            return;
        }
        if (active()) onToolCallUpdated(id, status, output);
        else if (tab->chat) tab->chat->updateToolCall(id, status, output);
    });
    connect(c, &AcpClient::contextUsage, this, [this, tab, alive, active](int used, int size) {
        if (!alive()) return;
        if (active()) onContextUsage(used, size);
        else if (size > 0) {
            tab->contextUsed = used;
            tab->contextSize = size;
            SessionMetrics::instance().noteContext(used, size);
        }
    });
    connect(c, &AcpClient::sessionTitle, this, [this, tab, alive, active](const QString &title) {
        if (!alive()) return;
        if (active()) onSessionTitle(title);
        else {
            tab->title = title;
            if (tab->client && !tab->client->sessionId().isEmpty())
                m_sessionTitles.insert(tab->client->sessionId(), title);
            updateTabChrome(tab.get());
            persistTabs();
        }
    });
    connect(c, &AcpClient::commandsUpdated, this, [this, tab, alive, active]() {
        if (!alive()) return;
        if (active()) onCommandsUpdated();
        else {
            QList<CommandCatalog::AdvertisedCommand> adv;
            for (const auto &cmd : tab->client->slashCommands())
                adv << CommandCatalog::AdvertisedCommand{cmd.name, cmd.description, cmd.hint};
            m_catalog.setAdvertised(adv);
        }
    });
    connect(c, &AcpClient::turnCompleted, this, [this, tab, alive, active](const QString &stopReason, qint64 in, qint64 out) {
        if (!alive()) return;
        if (active()) onTurnCompleted(stopReason, in, out);
        else onTabTurnCompleted(tab, stopReason, in, out);
    });
    connect(c, &AcpClient::processExited, this, [this, tab, alive, active](int code) {
        if (!alive()) return;
        if (active()) onProcessExited(code);
        else onTabProcessExited(tab, code);
    });
    connect(c, &AcpClient::turnFailed, this, [this, tab, alive, active](const QString &message) {
        if (!alive()) return;
        if (active()) onTurnFailed(message);
        else onTabTurnFailed(tab, message);
    });
    connect(c, &AcpClient::sessionFailed, this, [this, tab, alive, active](const QString &message) {
        if (!alive()) return;
        if (active()) onSessionFailed(message);
        else onTabSessionFailed(tab, message);
    });
    connect(c, &AcpClient::permissionRequested, this, [this, tab, alive](const AcpClient::PermissionRequest &request) {
        if (alive()) onTabPermissionRequested(tab, request);
    });
    connect(c, &AcpClient::permissionCancelled, this, [this, tab, alive, active](const QString &key) {
        if (!alive()) return;
        if (active()) onPermissionCancelled(key);
        else cancelTabPermission(tab->client, key);
    });
    connect(c, &AcpClient::agentRestarting, this, [this, tab, alive, active](int attempt, int delayMs) {
        if (!alive()) return;
        if (active()) onAgentRestarting(attempt, delayMs);
        else onTabAgentRestarting(tab, attempt, delayMs);
    });
    connect(c, &AcpClient::agentRestartFailed, this, [this, tab, alive, active](const QString &message) {
        if (!alive()) return;
        if (active()) onAgentRestartFailed(message);
        else onTabAgentRestartFailed(tab, message);
    });
    connect(c, &AcpClient::agentVersionChanged, this, [this, tab, alive, active](const QString &oldVersion, const QString &newVersion) {
        if (!alive()) return;
        if (active()) onAgentVersionChanged(oldVersion, newVersion);
        else {
            if (tab->chat)
                tab->chat->appendNotice(tr("Hermes updated %1 → %2 — refreshing commands").arg(oldVersion, newVersion),
                                        ChatBlock::Success);
            showToast(tr("Hermes updated %1 → %2").arg(oldVersion, newVersion), 5000);
            updateTabChrome(tab.get());
        }
    });
    connect(c, &AcpClient::sessionRestored, this, [this, tab, alive, active](const QString &sessionId) {
        if (!alive()) return;
        if (active()) onSessionRestored(sessionId);
        else onTabSessionRestored(tab, sessionId);
    });
    connect(c, &AcpClient::sessionRecreated, this, [this, tab, alive](const QString &oldId) {
        if (!alive() || !tab->chat) return;
        tab->chat->appendNotice(
            tr("Hermes couldn't reopen session %1 (it was created outside ACP); started a fresh session.")
                .arg(oldId.left(8)),
            ChatBlock::Warning);
    });
    connect(c, &AcpClient::sessionRestoreStarted, this, [this, tab, alive](const QString &) {
        if (!alive()) return;
        if (tab->chat) tab->chat->beginRestoreReplay();
    });
    connect(c, &AcpClient::userMessageChunk, this, [this, tab, alive](const QString &text) {
        if (!alive()) return;
        if (tab->chat && tab->chat->isRestoringReplay())
            tab->chat->appendRestoreReplayUserChunk(text);
    });
    connect(c, &AcpClient::quietCommandFinished, this, [this, alive, active](const QString &command, const QString &output, bool ok, int token) {
        if (alive() && active()) onQuietCommandFinished(command, output, ok, token);
    });
    connect(c, &AcpClient::sessionForked, this, [this, tab, alive, active](const QString &child, const QString &) {
        if (!alive()) return;
        if (!active()) return;
        CommandHostDialog *dlg = m_forkDialog.data();
        const QString title = m_forkTitle;
        const bool stay = m_forkStay;
        m_forkDialog.clear();
        m_forkTitle.clear();
        m_forkStay = false;
        if (dlg) dlg->endApply(true);
        if (stay) {
            showToast(tr("Branch saved. Open it from the session list when you want it."));
            refreshSessionList();
            return;
        }
        m_pendingTitle = title;
        resumeSession(child, m_client->sessionCwd());
        showToast(tr("Switched to the new branch."));
    });
    connect(c, &AcpClient::forkFailed, this, [this, tab, alive, active](const QString &message) {
        if (!alive()) return;
        if (!active()) return;
        const QString text = tr("Hermes couldn't branch this session: %1").arg(message);
        if (CommandHostDialog *dlg = m_forkDialog.data()) dlg->endApply(false, text);
        else showToast(text, 6000);
        m_forkDialog.clear();
        m_forkTitle.clear();
        m_forkStay = false;
    });
    connect(c, &AcpClient::configOptionsChanged, this, [this, alive, active, c]() {
        if (!alive()) return;
        rememberClientConfig(c);
        ProviderState::instance().syncSession(c, QStringLiteral("config-options"));
        if (active()) rebuildConfigCombos();
    });
    connect(c, &AcpClient::modesChanged, this, [this, alive, active, c]() {
        if (!alive()) return;
        rememberClientConfig(c);
        if (active()) rebuildConfigCombos();
    });
    connect(c, &AcpClient::configChangeSucceeded, this, [this, alive, active, c](const QString &id) {
        if (!alive()) return;
        ProviderState::instance().syncSession(c, QStringLiteral("config-succeeded"));
        if (!active()) return;
        if (!m_commandUi || m_commandUiWait != CommandUiWait::Apply || m_pendingConfigId != id)
            return;
        if (m_pendingPersistAsHermesDefault && !m_pendingPersistValue.isEmpty()) {
            const QString v = m_pendingPersistValue;
            m_commandUiWait = CommandUiWait::None;
            m_pendingConfigId.clear();
            m_pendingPersistLine.clear();
            m_pendingPersistAsHermesDefault = false;
            m_pendingPersistValue.clear();
            beginModelGlobalPersist(m_commandUi, v);
            return;
        }
        if (!m_pendingPersistLine.isEmpty()) {
            if (const int token = m_client->runQuietCommand(m_pendingPersistLine)) {
                m_commandUiQuietTokens.insert(token);
                m_commandUiWait = CommandUiWait::Persist;
                return;
            }
        }
        m_commandUiWait = CommandUiWait::None;
        m_pendingConfigId.clear();
        m_pendingPersistLine.clear();
        m_pendingPersistAsHermesDefault = false;
        m_pendingPersistValue.clear();
        m_commandUi->endApply(true);
    });
    connect(c, &AcpClient::configChangeFailed, this, [this, alive, active, c](const QString &id, const QString &message) {
        if (!alive()) return;
        ProviderState::instance().syncSession(c, QStringLiteral("config-failed"));
        if (!active()) return;
        rebuildConfigCombos();
        if (m_commandUi && m_commandUiWait == CommandUiWait::Apply && m_pendingConfigId == id) {
            m_commandUiWait = CommandUiWait::None;
            m_pendingConfigId.clear();
            m_pendingPersistLine.clear();
            m_pendingPersistAsHermesDefault = false;
            m_pendingPersistValue.clear();
            m_commandUi->endApply(false, message);
            return;
        }
        showToast(tr("Couldn't change %1: %2").arg(id, message), 6000);
    });
    connect(c, &AcpClient::sessionStopped, this, [this, tab, alive, active]() {
        if (!alive()) return;
        if (active()) { setActive(false); updateUiState(); }
        else { tab->active = false; updateTabChrome(tab.get()); }
    });
}

void MainWindow::onTabConnected(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->alive || !tab->client) return;
    tab->conn = Conn::Connected;
    tab->connError.clear();
    if (isActiveTab(tab.get())) { m_conn = Conn::Connected; m_connError.clear(); updateUiState(); }
    if (tab->pendingOpen != 0) {
        const int kind = tab->pendingOpen;
        const QString sid = tab->pendingResumeId;
        const QString dir = tab->pendingCwd.isEmpty() ? tab->cwd : tab->pendingCwd;
        tab->pendingOpen = 0;
        tab->pendingResumeId.clear();
        tab->pendingCwd.clear();
        if (isActiveTab(tab.get())) {
            onConnected();
            if (kind == 2 && !m_client->canResumeSessions()) {
                collapseRestoredTabs();
                return;
            }
            if (kind == 1) startSession(dir);
            else resumeSession(sid, dir, tab->resumeTitle.isEmpty() ? m_sessionTitles.value(sid) : tab->resumeTitle);
        } else {
            tab->opening = true;
            tab->active = false;
            tab->title = kind == 2
                ? (tab->resumeTitle.isEmpty() ? m_sessionTitles.value(sid) : tab->resumeTitle)
                : QString();
            tab->cwd = dir;
            tab->everOpened = true;
            if (tab->chat) tab->chat->clearConversation();
            const bool ok = kind == 1 ? tab->client->newSession(dir) : tab->client->resumeSession(sid, dir);
            if (!ok) {
                tab->opening = false;
                if (tab->restoring) {
                    handleRestoreFailure(tab);
                    return;
                }
                if (tab->chat) tab->chat->appendNotice(tr("Couldn't open the session in this tab."), ChatBlock::Error);
            }
            updateTabChrome(tab.get());
        }
        return;
    }
    if (isActiveTab(tab.get())) onConnected();
    else updateTabChrome(tab.get());
}

void MainWindow::onTabReady(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->alive || !tab->client) return;
    tab->opening = false;
    tab->active = true;
    tab->everOpened = true;
    if (tab->cwd.isEmpty()) tab->cwd = tab->client->sessionCwd();
    SessionMetrics::instance().beginSession(tab->client->sessionId());
    if (tab->chat) {
        tab->chat->hideBanner();
        tab->chat->finishRestoreReplay();
        tab->chat->setComposerEnabled(true, tr("Message Hermes…   / for commands"));
    }
    if (!tab->client->isRemote()
        && (!tab->client->configOptions().isEmpty() || !tab->client->availableModels().isEmpty())) {
        // A real model catalogue proves a provider. An empty one proves nothing:
        // checkProviderForTab() below asks `hermes status` asynchronously.
        tab->noProvider = false;
    }
    applyRememberedConfig(tab);
    ProviderState::instance().syncSession(tab->client, QStringLiteral("tab-ready"));
    checkProviderForTab(tab);
    if (!tab->pendingTitle.isEmpty()) {
        const QString title = tab->pendingTitle;
        tab->pendingTitle.clear();
        tab->client->runQuietCommand(QStringLiteral("/title ") + title);
        tab->title = title;
    }
    if (tab->title.isEmpty()) {
        const QString known = !tab->resumeTitle.isEmpty()
            ? tab->resumeTitle : m_sessionTitles.value(tab->client->sessionId());
        if (!known.isEmpty()) tab->title = known;
    }
    if (!tab->pendingPrompt.isEmpty() && tab->chat) {
        tab->error = false;
        tab->errorMessage.clear();
        const QString text = tab->pendingPrompt;
        const bool display = tab->pendingDisplay;
        tab->pendingPrompt.clear();
        if (display) tab->chat->appendUserMessage(text);
        tab->lastCommand = text.startsWith(QLatin1Char('/')) ? text.section(QLatin1Char(' '), 0, 0) : QString();
        if (tab->client->sendPrompt(text)) {
            tab->busy = true;
            tab->streamedChars = 0;
            tab->turnStartMs = QDateTime::currentMSecsSinceEpoch();
            tab->chat->setBusy(true, tab->lastCommand.isEmpty() ? tr("Thinking")
                                                                 : tr("Running %1").arg(tab->lastCommand.section(' ', 0, 0)));
        } else {
            tab->chat->appendNotice(tr("Couldn't send that to Hermes."), ChatBlock::Error);
        }
    }
    updateTabChrome(tab.get());
    if (tab->restoring) handleRestoreSuccess(tab);
    else persistTabs();
}

void MainWindow::onTabError(const std::shared_ptr<Tab> &tab, const QString &message) {
    if (!tab || !tab->alive || !tab->client) return;
    if (tab->busy && !tab->client->isBusy()) {
        tab->busy = false;
        if (tab->chat) { tab->chat->finalizeTurn(); tab->chat->setBusy(false); }
    }
    if (!tab->client->isConnected()) {
        tab->conn = Conn::Failed;
        tab->connError = message;
        tab->opening = false;
    } else {
        showToast(message, 6000);
    }
    updateTabChrome(tab.get());
}

void MainWindow::onTabMessageChunk(const std::shared_ptr<Tab> &tab, const QString &text) {
    if (!tab || !tab->alive) return;
    static const QRegularExpression noProvider(QStringLiteral("not connected to any (AI )?provider"),
                                               QRegularExpression::CaseInsensitiveOption);
    if (!tab->noProvider && text.contains(noProvider)) tab->noProvider = true;
    if (tab->chat) tab->chat->appendAgentChunk(text);
    tab->streamedChars += text.length();
    if (tab->noProvider) updateTabChrome(tab.get());
}

void MainWindow::onTabToolCallStarted(const std::shared_ptr<Tab> &tab, const QString &id,
                                      const QString &title, const QString &kind) {
    if (!tab || !tab->alive) return;
    SessionMetrics::instance().noteToolCall();
    if (tab->chat) tab->chat->addToolCall(id, title, kind);
}

void MainWindow::onTabTurnCompleted(const std::shared_ptr<Tab> &tab, const QString &stopReason,
                                    qint64 inputTokens, qint64 outputTokens) {
    if (!tab || !tab->alive) return;
    tab->busy = false;
    tab->error = false;
    tab->errorMessage.clear();
    if (tab->chat) {
        tab->chat->finalizeTurn();
        tab->chat->setBusy(false);
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    SessionMetrics::instance().endTurn(stopReason, inputTokens, outputTokens, now);
    const double secs = qMax<qint64>(1, now - tab->turnStartMs) / 1000.0;
    if (inputTokens > 0 || outputTokens > 0) {
        tab->tokensText = tr("↑ %1  ↓ %2 · %3 tok/s")
                              .arg(shortCount(inputTokens), shortCount(outputTokens))
                              .arg(outputTokens / secs, 0, 'f', 1);
        tab->tokensTip = tr("Last response: %1 input tokens, %2 output tokens in %3 s")
                             .arg(inputTokens).arg(outputTokens).arg(secs, 0, 'f', 1);
    }
    const qint64 elapsed = (now - tab->turnStartMs) / 1000;
    if (tab->turnStartMs > 0)
        tab->timerText = QStringLiteral("%1:%2").arg(elapsed / 60).arg(elapsed % 60, 2, 10, QLatin1Char('0'));
    if (tab->chat) {
        if (stopReason == QLatin1String("cancelled")) tab->chat->appendNotice(tr("Stopped"), ChatBlock::Warning);
        else if (stopReason == QLatin1String("max_tokens"))
            tab->chat->appendNotice(tr("Response cut short: the model hit its output limit."), ChatBlock::Warning);
        else if (stopReason == QLatin1String("refusal"))
            tab->chat->appendNotice(tr("The model declined to answer."), ChatBlock::Warning);
    }
    tab->lastCommand.clear();
    updateTabChrome(tab.get());
}

void MainWindow::onTabTurnFailed(const std::shared_ptr<Tab> &tab, const QString &message) {
    if (!tab || !tab->alive) return;
    tab->busy = false;
    tab->lastCommand.clear();
    const QString shown = ui::maskSecrets(message);
    tab->error = true;
    tab->errorMessage = shown;
    if (tab->chat) {
        tab->chat->finalizeTurn();
        tab->chat->setBusy(false);
        tab->chat->appendNotice(shown, ChatBlock::Error);
    }
    if (!isActiveTab(tab.get()))
        showToast(tr("A background session failed: %1").arg(shown.simplified().left(120)), 6000);
    updateTabChrome(tab.get());
}

void MainWindow::onTabSessionFailed(const std::shared_ptr<Tab> &tab, const QString &message) {
    if (!tab || !tab->alive) return;
    if (tab->chat) tab->chat->cancelRestoreReplay();
    if (tab->restoring) {
        handleRestoreFailure(tab);
        return;
    }
    tab->opening = false;
    tab->active = false;
    if (tab->chat) {
        if (!tab->pendingPrompt.isEmpty() && tab->chat->composerText().isEmpty())
            tab->chat->setComposerText(tab->pendingPrompt);
        tab->pendingPrompt.clear();
        tab->chat->appendNotice(tr("Couldn't open the session: %1").arg(ui::maskSecrets(message)), ChatBlock::Error);
    }
    updateTabChrome(tab.get());
}

void MainWindow::onTabProcessExited(const std::shared_ptr<Tab> &tab, int code) {
    if (!tab || !tab->alive) return;
    if (tab->chat) tab->chat->cancelRestoreReplay();
    if (tab->restoring) {
        handleRestoreFailure(tab);
        return;
    }
    if (tab->busy) {
        tab->busy = false;
        if (tab->chat) { tab->chat->finalizeTurn(); tab->chat->setBusy(false); }
    }
    tab->opening = false;
    tab->active = false;
    tab->conn = Conn::Failed;
    tab->connError = code == 0 ? tr("Hermes exited.") : tr("Hermes exited unexpectedly (code %1).").arg(code);
    updateTabChrome(tab.get());
}

void MainWindow::onTabAgentRestarting(const std::shared_ptr<Tab> &tab, int attempt, int delayMs) {
    if (!tab || !tab->alive) return;
    if (tab->busy) {
        tab->busy = false;
        if (tab->chat) { tab->chat->finalizeTurn(); tab->chat->setBusy(false); }
    }
    tab->conn = Conn::Reconnecting;
    tab->opening = false;
    tab->active = false;
    tab->connError = tr("Reconnecting (attempt %1, in %2 s)…").arg(attempt).arg(delayMs / 1000.0, 0, 'f', 1);
    updateTabChrome(tab.get());
}

void MainWindow::onTabAgentRestartFailed(const std::shared_ptr<Tab> &tab, const QString &message) {
    if (!tab || !tab->alive) return;
    if (tab->busy) {
        tab->busy = false;
        if (tab->chat) { tab->chat->finalizeTurn(); tab->chat->setBusy(false); }
    }
    tab->conn = Conn::Failed;
    tab->connError = message;
    updateTabChrome(tab.get());
}

void MainWindow::onTabSessionRestored(const std::shared_ptr<Tab> &tab, const QString &sessionId) {
    Q_UNUSED(sessionId);
    if (!tab || !tab->alive) return;
    tab->opening = false;
    tab->active = true;
    tab->everOpened = true;
    // The agent came back and the session resumed: the interrupted turn's
    // error state is recovered, not left dangling on the dot/tooltip.
    tab->error = false;
    tab->errorMessage.clear();
    SessionMetrics::instance().beginSession(tab->client->sessionId());
    if (tab->chat) {
        tab->chat->hideBanner();
        tab->chat->finishRestoreReplay();
        tab->chat->appendNotice(tr("Reconnected — session restored"), ChatBlock::Success);
    }
    if (!tab->client->isRemote()
        && (!tab->client->configOptions().isEmpty() || !tab->client->availableModels().isEmpty()))
        tab->noProvider = false;
    applyRememberedConfig(tab);
    ProviderState::instance().syncSession(tab->client, QStringLiteral("tab-ready"));
    checkProviderForTab(tab);
    updateTabChrome(tab.get());
    persistTabs();
}

void MainWindow::openNewSessionOnTab(const std::shared_ptr<Tab> &tab, const QString &dir) {
    if (!tab || !tab->client) return;
    tab->opening = true;
    tab->active = false;
    tab->error = false;
    tab->errorMessage.clear();
    tab->title.clear();
    tab->resumeTitle.clear();
    tab->restoreId.clear();
    tab->cwd = dir;
    tab->everOpened = true;
    if (tab->chat) tab->chat->clearConversation();
    if (!tab->client->newSession(dir)) {
        tab->opening = false;
        if (tab->chat) tab->chat->appendNotice(tr("Couldn't start a session in this tab."), ChatBlock::Error);
    }
    if (isActiveTab(tab.get())) { loadTabState(tab.get()); updateUiState(); }
    else updateTabChrome(tab.get());
}

void MainWindow::openResumeOnTab(const std::shared_ptr<Tab> &tab, const QString &sessionId, const QString &dir) {
    if (!tab || !tab->client) return;
    tab->opening = true;
    tab->active = false;
    tab->error = false;
    tab->errorMessage.clear();
    tab->title.clear();
    tab->resumeTitle.clear();
    tab->restoreId.clear();
    tab->cwd = dir;
    tab->everOpened = true;
    if (tab->chat) tab->chat->clearConversation();
    if (!tab->client->resumeSession(sessionId, dir)) {
        tab->opening = false;
        if (tab->chat) tab->chat->appendNotice(tr("Couldn't reopen that session."), ChatBlock::Error);
    }
    if (isActiveTab(tab.get())) { loadTabState(tab.get()); updateUiState(); }
    else updateTabChrome(tab.get());
}

bool MainWindow::newTab() {
    if (m_conn != Conn::Connected) {
        showToast(tr("Hermes isn't connected yet."));
        return false;
    }
    if (auto *cur = activeTab(); cur && isPristine(cur)) {
        startSession(cwd());
        return true;
    }
    const QString dir = cwd();
    auto tab = createTab(dir);
    tab->pendingOpen = 1;
    tab->pendingCwd = dir;
    const int idx = indexOfTab(tab.get());
    activateTab(idx);
    m_conn = Conn::Connecting;
    m_connError.clear();
    loadTabState(tab.get());
    updateUiState();
    startTabClient(tab);
    return true;
}

void MainWindow::resumeInNewTab(const QString &sessionId, const QString &dir) {
    if (m_conn != Conn::Connected) {
        showToast(tr("Hermes isn't connected yet."));
        return;
    }
    for (int i = 0; i < m_tabs.size(); ++i) {
        const auto &t = m_tabs.at(i);
        if (!t || !t->alive) continue;
        if ((t->client && t->client->sessionId() == sessionId) || t->pendingResumeId == sessionId) {
            activateTab(i);
            return;
        }
    }
    const QString d = dir.isEmpty() ? cwd() : dir;
    const QString knownTitle = m_sessionTitles.value(sessionId);
    if (auto *cur = activeTab(); cur && isPristine(cur)) {
        resumeSession(sessionId, d, knownTitle);
        return;
    }
    auto tab = createTab(d);
    tab->pendingOpen = 2;
    tab->pendingResumeId = sessionId;
    tab->pendingCwd = d;
    tab->resumeTitle = knownTitle;
    tab->title = knownTitle;
    const int idx = indexOfTab(tab.get());
    activateTab(idx);
    m_conn = Conn::Connecting;
    m_connError.clear();
    loadTabState(tab.get());
    updateUiState();
    startTabClient(tab);
}

void MainWindow::closeTabCleanup(const std::shared_ptr<Tab> &tab) {
    if (!tab) return;
    tab->alive = false;
    if (tab->client) {
        AcpClient *c = tab->client;
        tab->client = nullptr;
        QObject::disconnect(c, nullptr, this, nullptr);
        c->shutdown();
        c->deleteLater();
    }
    if (tab->chat) {
        ChatPane *ch = tab->chat;
        tab->chat = nullptr;
        if (m_stack) m_stack->removeWidget(ch);
        ch->deleteLater();
    }
    if (tab->button) {
        QWidget *b = tab->button.data();
        tab->button.clear();
        if (m_tabRowLayout) m_tabRowLayout->removeWidget(b);
        b->deleteLater();
    }
    tab->dot.clear();
    tab->label.clear();
    if (m_tabRow) m_tabRow->adjustSize();
}

bool MainWindow::closeTab(int index) {
    if (index < 0 || index >= m_tabs.size()) return false;
    auto tab = m_tabs.at(index);
    if (!tab) return false;
    const bool working = tab->busy || (tab->client && tab->client->isBusy());
    if (working) {
        QMessageBox box(this);
        box.setIcon(QMessageBox::Question);
        box.setWindowTitle(tr("Close Tab"));
        box.setText(tr("Hermes is still working in “%1”.").arg(tabTitle(index)));
        box.setInformativeText(tr("Close this tab and stop the response? The other tabs are not affected."));
        QPushButton *stopClose = box.addButton(tr("Stop && Close"), QMessageBox::DestructiveRole);
        QPushButton *cancel = box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(cancel);
        box.exec();
        if (box.clickedButton() != stopClose) return false;
        if (tab->client) tab->client->cancelTurn();
    }
    if (m_tabs.size() == 1) {
        // The last tab closing means the window closes, as in a tabbed editor.
        clearPersistedTabs();
        m_suppressPersist = true;
        close();
        return true;
    }
    const bool wasActive = index == m_activeTab;
    if (wasActive) {
        // Save the active members first so nothing is lost for the new tab.
        saveActiveTabState();
        if (auto *t = activeTab()) updateTabChrome(t);
    }
    closeTabCleanup(tab);
    m_tabs.removeAt(index);
    if (wasActive) {
        m_activeTab = -1;
        m_client = nullptr;
        m_chat = nullptr;
        const int next = qBound(0, index, m_tabs.size() - 1);
        // loadTabState runs inside activateTab; ensure no old m_activeTab save
        // happens by setting the index through activateTab's normal path.
        m_activeTab = -1;
        activateTab(next);
    } else if (index < m_activeTab) {
        --m_activeTab;
    }
    emit tabCountChanged(m_tabs.size());
    if (m_activeTab >= 0) revealActiveTab();
    persistTabs();
    return true;
}

// ─── Dynamic command menus ────────────────────────────────────────────────

void MainWindow::addCommandToMenu(QMenu *menu, const CommandCatalog::Command &cmd) {
    const QString slash = QLatin1Char('/') + cmd.name;
    const QString syntax = cmd.argsHint.isEmpty() ? slash : slash + QLatin1Char(' ') + cmd.argsHint;
    QString tip = syntax;
    if (!cmd.description.isEmpty()) tip += QStringLiteral(" — ") + cmd.description;
    if (CommandUi::isGatewayOnly(cmd.name))
        tip += QLatin1Char(' ') + tr("(For messaging gateways such as Telegram or Discord; the desktop session can't run it.)");
    else if (CommandUi::isVoiceCommand(cmd.name))
        tip += QLatin1Char(' ') + tr("(Voice chat in the Hermes terminal.)");
    if (!cmd.aliases.isEmpty())
        tip += QStringLiteral("  (") + tr("also") + QStringLiteral(" /") + cmd.aliases.join(QStringLiteral(", /")) + QLatin1Char(')');
    const QIcon icon = theme().icon(cmd.icon);
    const QString name = cmd.name;

    auto finish = [&](QAction *a) {
        a->setProperty("catalogCommand", name);
        a->setProperty("themeIcon", cmd.icon);
        a->setToolTip(tip);
        a->setStatusTip(tip);
        a->setIcon(icon);
    };

    // Every command opens its dialog (or the Command console). Choice
    // submenus that echoed "/name choice" into the chat are gone.
    QString label = (cmd.takesArgs() || CommandUi::hasNativeUi(cmd.name))
                        ? cmd.label + QStringLiteral("…") : cmd.label;
    label.replace(QLatin1Char('&'), QStringLiteral("&&"));
    if (CommandUi::isGatewayOnly(cmd.name)) label += QLatin1Char(' ') + tr("(gateway only)");
    else if (CommandUi::isVoiceCommand(cmd.name)) label += QLatin1Char(' ') + tr("(voice)");
    QAction *a = menu->addAction(label);
    finish(a);
    connect(a, &QAction::triggered, this, [this, name]() { triggerCommand(name); });
}

QList<CommandCatalog::Command> MainWindow::unlistedNativeCommands(const QString &groupId) const {
    // Bug 008: Hermes 0.23's ACP /commands leaves out export, import, skills,
    // snapshot, cron, plugins, toolsets, subscription, reload…, although their
    // dialogs exist. List every native dialog; ones not discovered are marked.
    QList<CommandCatalog::Command> out;
    if (m_catalog.commands().isEmpty()) return out;   // nothing discovered yet
    for (const QString &n : CommandUi::nativeCommandNames()) {
        if (m_catalog.contains(n) || CommandUi::isHiddenChrome(n) || CommandUi::isAppLink(n)) continue;
        if (n == QLatin1String("subgoal")) continue;   // reached from the Goal dialog
        CommandCatalog::Command c;
        c.name = n;
        c.label = CommandCatalog::labelFor(n);
        c.group = CommandCatalog::groupFor(n, false);
        c.icon = CommandCatalog::iconFor(n, c.group);
        if (c.group != groupId) continue;
        c.description = tr("Not listed by Hermes; Consiglio dialog.");
        out << c;
    }
    std::sort(out.begin(), out.end(), [](const CommandCatalog::Command &a, const CommandCatalog::Command &b) {
        return a.label.localeAwareCompare(b.label) < 0;
    });
    return out;
}

void MainWindow::rebuildCommandMenus() {
    // Dialogs read subcommand syntax from what this Hermes advertises.
    QHash<QString, QString> hints;
    for (const auto &c : m_catalog.commands()) {
        if (c.argsHint.isEmpty()) continue;
        hints.insert(c.name.toLower(), c.argsHint);
        for (const QString &a : c.aliases) hints.insert(a.toLower(), c.argsHint);
    }
    CommandUi::setLiveHints(hints);
    if (!m_hermesMenu) return;
    for (QAction *a : qAsConst(m_dynamicSessionActions)) { m_sessionMenu->removeAction(a); a->deleteLater(); }
    m_dynamicSessionActions.clear();

    // Collect actions a menu gains so they can be removed on the next rebuild.
    auto track = [](QMenu *menu, QList<QAction *> &list, const std::function<void()> &build) {
        const QList<QAction *> before = menu->actions();
        build();
        for (QAction *a : menu->actions()) if (!before.contains(a)) list << a;
    };

    const auto sessionCmds = m_catalog.commandsInGroup(QStringLiteral("session"));
    const auto extraSession = unlistedNativeCommands(QStringLiteral("session"));
    if (!sessionCmds.isEmpty() || !extraSession.isEmpty()) {
        track(m_sessionMenu, m_dynamicSessionActions, [&]() {
            m_sessionMenu->addSection(tr("Hermes Session Commands"));
            for (const auto &c : sessionCmds) {
                if (CommandUi::isHiddenChrome(c.name)) continue;
                addCommandToMenu(m_sessionMenu, c);
            }
            for (const auto &c : extraSession) addCommandToMenu(m_sessionMenu, c);
        });
    }

    m_hermesMenu->clear();
    bool any = false;
    for (const auto &g : CommandCatalog::groups()) {
        if (g.id == QLatin1String("session")) continue;
        auto cmds = m_catalog.commandsInGroup(g.id);
        cmds += unlistedNativeCommands(g.id);
        bool anyVisible = false;
        for (const auto &c : cmds) if (!CommandUi::isHiddenChrome(c.name)) { anyVisible = true; break; }
        if (!anyVisible) continue;
        QMenu *sub = m_hermesMenu->addMenu(theme().icon(g.icon), QString(g.title).replace(QLatin1Char('&'), QStringLiteral("&&")));
        sub->menuAction()->setProperty("themeIcon", g.icon);
        sub->menuAction()->setProperty("catalogGroup", g.id);
        sub->setToolTipsVisible(true);
        for (const auto &c : cmds) {
            if (CommandUi::isHiddenChrome(c.name)) continue;
            addCommandToMenu(sub, c);
        }
        any = true;
    }
    if (!any) {
        QAction *none = m_hermesMenu->addAction(tr("Start a session to load Hermes commands"));
        none->setEnabled(false);
    }
    m_hermesMenu->addSeparator();
    m_hermesMenu->addAction(m_actions.value("app:palette"));
    m_hermesMenu->addAction(m_actions.value("app:command-console"));
    m_hermesMenu->addAction(m_actions.value("app:refresh-commands"));
    m_hermesMenu->addSeparator();
    m_hermesMenu->addAction(m_actions.value("app:configure-provider"));
    m_hermesMenu->addAction(m_actions.value("app:config-backups"));
    m_hermesMenu->addAction(m_actions.value("app:configuration"));
    m_hermesMenu->addAction(m_actions.value("app:check-updates"));
    m_hermesMenu->addAction(m_actions.value("app:restart"));
    updateActionStates();
}

void MainWindow::rememberClientConfig(AcpClient *client) {
    if (!client) return;
    if (!client->configOptions().isEmpty()) {
        m_lastConfigOptions = client->configOptions();
        m_lastModels = client->availableModels();
        m_lastModelId = client->currentModelId();
    }
    if (!client->sessionModes().isEmpty()) {
        m_lastSessionModes = client->sessionModes();
        m_lastCurrentMode = client->currentModeId();
    }
}

void MainWindow::applyRememberedConfig(const std::shared_ptr<Tab> &tab) {
    // session/resume answers often have no configOptions/model catalogue.
    // A resumed tab keeps every picker the same Hermes configuration offered
    // before, filling only ids its agent did not supply so the agent's own
    // reply still wins where it has one.
    if (!tab || !tab->alive || !tab->client) return;
    AcpClient *c = tab->client;
    if (!c->isResumedSession()) return;
    if (m_lastConfigOptions.isEmpty() && m_lastSessionModes.isEmpty()) return;
    QList<AcpClient::ConfigOption> options = c->configOptions();
    QSet<QString> have;
    for (const auto &o : qAsConst(options)) have.insert(o.id);
    bool changed = false;
    for (const auto &o : qAsConst(m_lastConfigOptions)) {
        if (have.contains(o.id)) continue;
        options.append(o);
        changed = true;
    }
    QList<AcpClient::SessionMode> modes = c->sessionModes();
    if (modes.isEmpty() && !m_lastSessionModes.isEmpty()) {
        modes = m_lastSessionModes;
        changed = true;
    }
    if (!changed) return;
    const QString mode = !c->currentModeId().isEmpty() ? c->currentModeId() : m_lastCurrentMode;
    const QStringList models = !c->availableModels().isEmpty() ? c->availableModels() : m_lastModels;
    const QString modelId = !c->currentModelId().isEmpty() ? c->currentModelId() : m_lastModelId;
    c->adoptSessionConfig(options, modes, mode, models, modelId);
}

void MainWindow::rebuildConfigCombos() {
    if (!m_toolbar) return;
    if (m_client) ProviderState::instance().setActiveClient(m_client);
    for (QAction *a : qAsConst(m_configActions)) { m_toolbar->removeAction(a); }
    for (QComboBox *c : qAsConst(m_configCombos)) c->deleteLater();
    m_configActions.clear();
    m_configCombos.clear();
    if (!m_client->isReady()) { updateModelLabel(); return; }

    static const QString kSetDefault = QStringLiteral("__consiglio_set_as_hermes_default__");
    Theme &t = theme();
    auto addCombo = [&](const QString &key, const QString &category, const QString &name, const QString &description,
                        const QList<AcpClient::ConfigChoice> &choices, const QString &current,
                        std::function<void(QComboBox *, int)> apply) {
        if (choices.isEmpty()) return;
        auto *combo = new ui::ElidedCombo(m_toolbar);
        combo->setObjectName(QStringLiteral("toolbarCombo"));
        combo->setProperty("configId", key);
        combo->setProperty("configCategory", category);
        combo->setProperty("sessionValue", current);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
        combo->setMaximumWidth(t.px(category == QLatin1String("model") ? 360 : 200));
        if (category == QLatin1String("model")) combo->setMinimumWidth(t.px(220));
        combo->setFocusPolicy(Qt::TabFocus);
        combo->setCursor(Qt::PointingHandCursor);
        const QString iconName = category == QLatin1String("model") ? QStringLiteral("cpu")
                               : category == QLatin1String("thought_level") ? QStringLiteral("brain")
                               : category == QLatin1String("mode") ? QStringLiteral("shield-check")
                               : QStringLiteral("sliders-horizontal");
        const QIcon itemIcon = t.icon(iconName);
        combo->setIconSize(QSize(t.px(14), t.px(14)));
        combo->setProperty("themeIcon", iconName);
        const bool isModel = category == QLatin1String("model");
        QString lastGroup;
        QSet<QString> seenModelKeys;
        for (const auto &c : choices) {
            if (isModel) {
                ModelRef ref = ProviderState::instance().parseChoice(c.value, c.name, c.group);
                if (!ref.valid) continue;
                const QString identity = ref.key();
                if (seenModelKeys.contains(identity)) continue;
                seenModelKeys.insert(identity);
                if (!c.group.isEmpty() && c.group != lastGroup) {
                    if (combo->count() > 0) combo->insertSeparator(combo->count());
                    lastGroup = c.group;
                }
                combo->addItem(itemIcon, ref.label(), c.value);
                const int i = combo->count() - 1;
                combo->setItemData(i, c.group, Qt::UserRole + 1);
                combo->setItemData(i, QVariant::fromValue(ref), Qt::UserRole + 2);
                combo->setItemData(i, ref.tooltip(), Qt::ToolTipRole);
                continue;
            }
            if (!c.group.isEmpty() && c.group != lastGroup) {
                if (combo->count() > 0) combo->insertSeparator(combo->count());
                lastGroup = c.group;
            }
            combo->addItem(itemIcon, ui::displayChoice(c.name.isEmpty() ? c.value : c.name), c.value);
            const int i = combo->count() - 1;
            combo->setItemData(i, c.group, Qt::UserRole + 1);
            QString itemTip = c.description;
            if (!c.group.isEmpty()) itemTip = c.group + (itemTip.isEmpty() ? QString() : QStringLiteral(" — ") + itemTip);
            if (!itemTip.isEmpty()) combo->setItemData(i, itemTip, Qt::ToolTipRole);
        }
        int idx = combo->findData(current);
        if (idx >= 0) combo->setCurrentIndex(idx);
        else if (!current.isEmpty()) {
            combo->insertItem(0, itemIcon, isModel ? ProviderState::instance().parseChoice(current).label() : current, current);
            if (isModel) combo->setItemData(0, QVariant::fromValue(ProviderState::instance().parseChoice(current)), Qt::UserRole + 2);
            combo->setCurrentIndex(0);
            idx = 0;
        }
        if (isModel) {
            // A clear power action beside session-only selection. Selecting a
            // normal item only switches this tab's ACP session model; this
            // item opens the same Hermes-default apply confirmation.
            if (combo->count() > 0) combo->insertSeparator(combo->count());
            combo->addItem(itemIcon, tr("Set as Hermes default for new sessions…"), kSetDefault);
            const int special = combo->count() - 1;
            combo->setItemData(special, tr("Make this session's model the Hermes default for new sessions "
                                           "(confirm + config backup; config.yaml changes). Plain selection "
                                           "only changes this tab's session model."), Qt::ToolTipRole);
            if (idx < 0) combo->setCurrentIndex(0);
        }
        auto describeCurrent = [combo, name, description, isModel]() {
            if (!combo) return;
            const int i = combo->currentIndex();
            if (isModel) {
                const ModelRef ref = i >= 0 ? combo->itemData(i, Qt::UserRole + 2).value<ModelRef>() : ModelRef();
                if (!ref.valid) return;
                const ModelRef g = ProviderState::instance().globalDefault();
                const QString gText = g.valid ? g.label()
                                    : ProviderState::instance().globalDisplayLine();
                QString tip = tr("Model for this session (this tab) · this session only · Hermes default: %1")
                                  .arg(gText);
                tip += QLatin1Char('\n') + ref.tooltip();
                if (!description.isEmpty()) tip = description + QLatin1Char('\n') + tip;
                tip += QLatin1Char('\n') + tr("Scope: Model for this session (this tab) — changes only this tab's "
                                              "next turn; Hermes default for new sessions and config.yaml are "
                                              "unchanged. Choose “Set as Hermes default for new sessions…” to "
                                              "persist it.");
                ui::describe(combo, tr("Model for this session (this tab): %1").arg(ref.label()), tip);
                return;
            }
            const QString itemText = combo->currentText();
            const QString value = combo->currentData().toString();
            const QString group = i >= 0 ? combo->itemData(i, Qt::UserRole + 1).toString() : QString();
            QString full = itemText;
            if (!group.isEmpty() && !full.contains(group, Qt::CaseInsensitive))
                full = group + QStringLiteral(" · ") + full;
            if (!value.isEmpty() && value.contains(QLatin1Char(':')) && !full.contains(value))
                full += QStringLiteral(" (%1)").arg(value);
            const QString tip = description.isEmpty() ? full
                                                      : QStringLiteral("%1 — %2").arg(full, description);
            ui::describe(combo, QStringLiteral("%1: %2").arg(name, full), tip);
        };
        describeCurrent();
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [combo, describeCurrent, isModel](int) {
                    if (isModel) {
                        const QString v = combo->currentData().toString();
                        if (!v.isEmpty() && v != kSetDefault) combo->setProperty("sessionValue", v);
                    }
                    describeCurrent();
                });
        connect(combo, QOverload<int>::of(&QComboBox::activated), this, [combo, apply](int i) {
            apply(combo, i);
        });
        m_configActions << m_toolbar->insertWidget(m_configAnchor, combo);
        m_configCombos.insert(key, combo);
    };

    // Order: model, reasoning, mode, then anything else Hermes adds.
    auto rank = [](const AcpClient::ConfigOption &o) {
        if (o.category == QLatin1String("model")) return 0;
        if (o.category == QLatin1String("thought_level")) return 1;
        if (o.category == QLatin1String("mode")) return 2;
        return 3;
    };
    QList<AcpClient::ConfigOption> options = m_client->configOptions();
    std::stable_sort(options.begin(), options.end(), [&](const auto &a, const auto &b) { return rank(a) < rank(b); });
    bool haveMode = false;
    for (const auto &o : options) {
        if (o.type != QLatin1String("select")) continue;
        if (m_noProvider && (o.category == QLatin1String("model") || o.id == QLatin1String("model"))) continue;
        if (o.category == QLatin1String("mode")) haveMode = true;
        const QString id = o.id;
        const QString category = o.category;
        const bool isModel = category == QLatin1String("model") || id == QLatin1String("model");
        addCombo(id, o.category, o.name.isEmpty() ? id : o.name, o.description, o.choices, o.currentValue,
                 [this, id, isModel](QComboBox *combo, int i) {
                     const QVariant data = combo->itemData(i);
                     const QString value = data.toString();
                     if (isModel) {
                         ModelRef ref = combo->itemData(i, Qt::UserRole + 2).value<ModelRef>();
                         if (value == kSetDefault) {
                             const int restore = combo->findData(combo->property("sessionValue").toString());
                             if (restore >= 0) {
                                 ref = combo->itemData(restore, Qt::UserRole + 2).value<ModelRef>();
                                 QSignalBlocker block(combo);
                                 combo->setCurrentIndex(restore);
                             }
                             if (!ref.valid) return;
                             if (m_client->isRemote() || !HostManager::active().isLocal()) {
                                 showToast(tr("Hermes runs on %1 — set its default there. No local config was "
                                              "changed; this session's model is unchanged.")
                                               .arg(HostManager::active().displayName()), 9000);
                                 return;
                             }
                             ProviderState::instance().applyHermesDefault(ref, QStringLiteral("session-picker"), this,
                                 [this](const HermesConfig::Result &r) {
                                     if (r.outcome == HermesConfig::Outcome::Cancelled)
                                         showToast(tr("Nothing was changed — the Hermes default for new sessions is "
                                                      "unchanged."));
                                     else if (r.outcome == HermesConfig::Outcome::Failed)
                                         showToast(tr("Couldn't set the Hermes default: %1").arg(r.error), 8000);
                                 });
                             return;
                         }
                         QString previous;
                         for (const auto &opt : m_client->configOptions()) {
                             if (opt.id == id || opt.category == QLatin1String("model")) {
                                 previous = opt.currentValue;
                                 break;
                             }
                         }
                         QString error;
                         if (!ProviderState::instance().switchSessionModel(m_client, ref, &error)) {
                             showToast(error.isEmpty() ? tr("Couldn't change the session model right now.") : error, 7000);
                             const int restore = combo->findData(previous);
                             if (restore >= 0) {
                                 QSignalBlocker block(combo);
                                 combo->setCurrentIndex(restore);
                             }
                             updateModelLabel();
                             return;
                         }
                         updateModelLabel();
                         return;
                     }
                     if (!m_client->setConfigOption(id, value))
                         showToast(tr("Couldn't change that setting right now."));
                     updateModelLabel();
                 });
    }
    if (!haveMode && !m_client->sessionModes().isEmpty()) {
        QList<AcpClient::ConfigChoice> modes;
        for (const auto &m : m_client->sessionModes()) modes << AcpClient::ConfigChoice{m.id, m.name, m.description, QString()};
        addCombo(QStringLiteral("__mode"), QStringLiteral("mode"), tr("Mode"), tr("How Hermes works in this session"), modes,
                 m_client->currentModeId(), [this](QComboBox *, int i) {
                     Q_UNUSED(i);
                 });
        // Legacy mode combo needs its own activated wiring (addCombo callback is per item).
        if (QComboBox *mc = m_configCombos.value(QStringLiteral("__mode"))) {
            connect(mc, QOverload<int>::of(&QComboBox::activated), this, [this, mc](int i) {
                m_client->setMode(mc->itemData(i).toString());
            });
        }
    }
    if (!m_configActions.isEmpty()) {
        auto *sep = new QAction(this);
        sep->setSeparator(true);
        m_toolbar->insertAction(m_configAnchor, sep);
        m_configActions << sep;
    }
    updateModelLabel();
    updateResponsive();
}

void MainWindow::rebuildPalette() {
    if (!m_palette) return;
    QList<PaletteAction> list;
    auto app = [&](const char *id, const QString &group) {
        QAction *a = m_actions.value(QString::fromLatin1(id));
        if (!a) return;
        PaletteAction p;
        p.id = QString::fromLatin1(id);
        p.label = a->text().remove(QLatin1Char('&'));
        if (p.label.endsWith(QStringLiteral("…"))) p.label.chop(1);
        p.shortcut = a->shortcut().toString(QKeySequence::NativeText);
        p.description = a->statusTip();
        p.group = group;
        p.icon = a->property("themeIcon").toString();
        p.enabled = a->isEnabled();
        list << p;
    };
    const QString consiglio = tr("Consiglio");
    for (const char *id : {"app:new-session", "app:new-tab", "app:close-tab", "app:stop", "app:end-session", "app:workspace",
                           "app:sidebar", "app:settings", "app:theme-light", "app:theme-dark",
                           "app:theme-system", "app:shortcuts"})
        app(id, consiglio);
    const QString setup = tr("Hermes Setup");
    for (const char *id : {"app:configure-provider", "app:cloud-provider", "app:config-backups",
                           "app:configuration", "app:check-updates",
                           "app:restart", "app:command-console", "app:refresh-commands", "app:docs"})
        app(id, setup);

    for (const auto &c : m_catalog.commands()) {
        if (CommandUi::isHiddenChrome(c.name)) continue;
        PaletteAction p;
        p.id = QLatin1Char('/') + c.name;
        p.label = c.label;
        p.description = c.description;
        const auto g = CommandCatalog::group(c.group);
        p.group = tr("Hermes · %1").arg(g.title);
        p.icon = c.icon;
        p.detail = c.argsHint.isEmpty() ? p.id : p.id + QLatin1Char(' ') + c.argsHint;
        p.keywords = p.id + QLatin1Char(' ') + c.name;
        for (const QString &al : c.aliases) p.keywords += QStringLiteral(" /") + al;
        p.badge = CommandUi::badgeFor(c.name);
        p.keywords += QLatin1Char(' ') + p.badge;
        p.enabled = m_conn == Conn::Connected;
        list << p;
    }
    for (const auto &g : CommandCatalog::groups()) {
        for (const auto &c : unlistedNativeCommands(g.id)) {
            PaletteAction p;
            p.id = QLatin1Char('/') + c.name;
            p.label = c.label;
            p.description = c.description;
            p.group = tr("Hermes · %1").arg(g.title);
            p.icon = c.icon;
            p.detail = p.id;
            p.keywords = p.id + QLatin1Char(' ') + c.name;
            p.badge = CommandUi::badgeFor(c.name);
            p.enabled = m_conn == Conn::Connected;
            list << p;
        }
    }
    m_palette->setActions(list);
}

void MainWindow::openPalette(const QString &query, bool fromComposer) {
    if (!m_palette) return;
    m_slashPaletteFromComposer = fromComposer;
    m_palette->open(query);
}

bool MainWindow::composerLineIsCommand(const QString &firstLine) const {
    if (!firstLine.startsWith(QLatin1Char('/'))) return false;
    static const QRegularExpression ws(QStringLiteral("\\s"));
    const QString rest = firstLine.mid(1);
    const bool hasSpace = rest.contains(ws);
    const QString token = rest.section(ws, 0, 0).toLower();
    if (token.contains(QLatin1Char('/'))) return false;   // "/home/rick/x" is a path
    if (token.isEmpty()) return !hasSpace;                // "/" yes, "/ " no
    bool exact = false, prefix = false;
    auto consider = [&](const QString &raw) {
        const QString n = raw.toLower();
        if (n.isEmpty()) return;
        if (n == token) exact = true;
        if (n.startsWith(token)) prefix = true;
    };
    for (const auto &c : m_catalog.commands()) {
        consider(c.name);
        for (const QString &a : c.aliases) consider(a);
    }
    if (m_client) {
        for (const auto &c : m_client->slashCommands()) consider(c.name);
    }
    if (m_palette) {
        for (const auto &p : m_palette->actions()) {
            if (p.id.startsWith(QLatin1Char('/'))) consider(p.id.mid(1));
        }
    }
    // A space after the first word means the command name must be exact —
    // "/hello world" is prose, "/title Design review" is the title command.
    return hasSpace ? exact : prefix;
}

void MainWindow::closeComposerCommandMenu() {
    if (m_palette && m_palette->isOpen() && m_palette->composerMode())
        m_palette->closeOverlay();
    if (m_chat) m_chat->setCommandMenuActive(false);
}

void MainWindow::updateComposerCommandMenu() {
    if (!m_palette || !m_chat) return;
    if (m_palette->isOpen() && !m_palette->composerMode()) return; // Ctrl+K palette is open
    const QString text = m_chat->composerText();
    const QString firstLine = text.section(QLatin1Char('\n'), 0, 0);
    if (!composerLineIsCommand(firstLine)) {
        closeComposerCommandMenu();
        return;
    }
    const QRect anchor = m_chat->composerGeometryIn(this);
    if (m_palette->isOpen() && m_palette->composerMode())
        m_palette->updateComposer(text, anchor);
    else
        m_palette->openComposer(text, anchor);
    m_chat->setCommandMenuActive(true);
}

void MainWindow::refreshCommands() { startDiscovery(true); }

void MainWindow::startDiscovery(bool force) {
    if (!m_client->isReady()) return;
    QList<CommandCatalog::AdvertisedCommand> adv;
    for (const auto &c : m_client->slashCommands()) adv << CommandCatalog::AdvertisedCommand{c.name, c.description, c.hint};
    m_catalog.setAdvertised(adv);
    const QString version = m_client->agentVersion();
    if (!force && m_discoveredVersion == version && m_catalog.listingComplete()) return;
    if (m_discoveryPages > 0) return;   // already running
    m_discoveredVersion = version;
    m_discoveryPages = 1;
    m_catalog.beginListing();
    if (const int token = m_client->runQuietCommand(QStringLiteral("/commands 1")))
        m_discoveryQuietTokens.insert(token);
    else
        m_discoveryPages = 0;
}

void MainWindow::onQuietCommandFinished(const QString &command, const QString &output, bool ok, int token) {
    const bool forCommandUi = token > 0 && m_commandUiQuietTokens.remove(token);
    const bool forDiscovery = token > 0 && m_discoveryQuietTokens.remove(token);
    if (forCommandUi && m_commandUi && m_commandUiWait != CommandUiWait::None) {
        finishCommandHostQuiet(command, output, ok);
        return;
    }
    // Discovery pages always go to the catalog. Tokens keep them from being
    // ingested as a command-dialog seed when both run on the quiet channel.
    if (forDiscovery || (m_discoveryPages > 0 && command.startsWith(QLatin1String("/commands")))) {
        if (!command.startsWith(QLatin1String("/commands"))) return;
        if (!ok) { m_discoveryPages = 0; return; }
        const auto page = CommandCatalog::parsePage(output);
        if (!page.valid) {
            // Not a catalog page (an older/newer Hermes without /commands):
            // the ACP-advertised commands are all we have, and that's fine.
            m_discoveryPages = 0;
            return;
        }
        const int next = m_catalog.addListedPage(page);
        if (next > 0 && m_discoveryPages < kMaxDiscoveryPages) {
            ++m_discoveryPages;
            if (const int tok = m_client->runQuietCommand(QStringLiteral("/commands %1").arg(next)))
                m_discoveryQuietTokens.insert(tok);
            else
                m_discoveryPages = 0;
            return;
        }
        m_discoveryPages = 0;
        m_catalog.saveCache(m_client->agentVersion());
        return;
    }
    // A stale command-UI token after the dialog closed is ignored on purpose.
}

// ─── Running commands ─────────────────────────────────────────────────────

bool MainWindow::runCommand(const QString &line) {
    const QString text = line.trimmed();
    if (text.isEmpty()) return false;
    if (m_conn != Conn::Connected) {
        showToast(tr("Hermes isn't connected yet."));
        return false;
    }
    if (m_busy || m_client->isBusy()) {
        showToast(tr("Hermes is busy — wait for the response to finish, or press Esc to stop it."));
        return false;
    }
    sendOrQueue(text, true);
    return true;
}

void MainWindow::sendOrQueue(const QString &text, bool display) {
    if (!m_client->isReady()) {
        m_pendingPrompt = text;
        m_pendingDisplay = display;
        if (!m_opening) startSession(cwd());
        return;
    }
    if (display) m_chat->appendUserMessage(text);
    m_lastCommand = text.startsWith(QLatin1Char('/')) ? text.section(QLatin1Char(' '), 0, 0) : QString();
    if (!m_client->sendPrompt(text)) {
        m_chat->appendNotice(tr("Couldn't send that to Hermes."), ChatBlock::Error);
        return;
    }
    beginTurnUi();
}

QDialog *MainWindow::createCommandDialog(const QString &name, const QString &prefill) {
    QString key = name;
    if (key.startsWith(QLatin1Char('/'))) key.remove(0, 1);
    const CommandPlan plan = CommandUi::planFor(key);
    CommandCatalog::Command cmd = m_catalog.command(plan.name.isEmpty() ? key : plan.name);
    if (cmd.name.isEmpty() && !key.isEmpty()) {
        cmd.name = plan.name.isEmpty() ? key : plan.name;
        cmd.label = CommandCatalog::labelFor(cmd.name);
        cmd.group = CommandCatalog::groupFor(cmd.name, false);
        cmd.icon = CommandCatalog::iconFor(cmd.name, cmd.group);
    }
    if (!CommandUi::hasNativeUi(key) || CommandUi::isAppLink(key)) {
        if (cmd.name.isEmpty()) {
            QString line = prefill;
            if (line.isEmpty() && !key.isEmpty()) line = QLatin1Char('/') + key;
            return CommandDialog::console(this, line);
        }
        auto *d = new CommandDialog(cmd, this);
        if (!prefill.isEmpty()) d->setArguments(prefill);
        return d;
    }
    auto *d = new CommandHostDialog(plan, cmd, this);
    d->setConfigOptions(m_client->configOptions(), m_client->availableModels());
    d->setSessionTitle(m_sessionTitle);
    if (!prefill.isEmpty()) d->setTextArgument(prefill);
    return d;
}

void MainWindow::triggerCommand(const QString &rawName, const QString &prefill) {
    QString name = rawName;
    if (name.startsWith(QLatin1Char('/'))) name.remove(0, 1);
    const CommandPlan plan = CommandUi::planFor(name);
    if (handleCommandAppLink(plan)) return;
    if (m_conn != Conn::Connected) { showToast(tr("Hermes isn't connected yet.")); return; }
    QScopedPointer<QDialog> dlg(createCommandDialog(name, prefill));
    if (auto *host = qobject_cast<CommandHostDialog *>(dlg.data())) {
        wireCommandDialog(host);
        QWidget *focusBefore = QApplication::focusWidget();
        dlg->exec();
        // Closing a modal command dialog (Save or Cancel/Esc) gives focus back
        // to the window/field the user came from.
        if (focusBefore && focusBefore->isVisible() && focusBefore->window() == this)
            focusBefore->setFocus(Qt::OtherFocusReason);
        if (m_commandUi == host) {
            m_commandUi.clear();
            m_commandUiWait = CommandUiWait::None;
            m_pendingConfigId.clear();
            m_pendingPersistLine.clear();
            m_commandUiQuietTokens.clear();
        }
        return;
    }
    if (dlg->exec() == QDialog::Accepted) {
        if (auto *cd = qobject_cast<CommandDialog *>(dlg.data())) {
            const QString line = cd->commandLine();
            // The console of an unknown command sends it; one that names a
            // command with its own dialog opens that dialog instead.
            const QString typed = line.trimmed().section(QLatin1Char(' '), 0, 0).mid(1).toLower();
            if (typed == name || !openDialogForTypedCommand(line)) runCommand(line);
        }
    }
}

bool MainWindow::handleCommandAppLink(const CommandPlan &plan) {
    if (plan.archetype != CommandArchetype::AppLink) return false;
    switch (plan.apply) {
    case CommandApply::OpenPalette:
        openPalette();
        return true;
    case CommandApply::OpenSettings:
        openSettings(plan.settingsPage.isEmpty() ? QStringLiteral("config") : plan.settingsPage);
        return true;
    case CommandApply::CheckUpdates: {
        if (SettingsDialog *dlg = openSettings(QStringLiteral("agent"))) dlg->checkForUpdates();
        return true;
    }
    case CommandApply::FocusSessions: {
        QAction *sidebar = m_actions.value(QStringLiteral("app:sidebar"));
        if (sidebar && !sidebar->isChecked()) sidebar->trigger();
        else if (m_rail) m_rail->setVisible(true);
        if (m_rail) m_rail->setFocus();
        return true;
    }
    case CommandApply::StopTurn:
        onPaletteAction(QStringLiteral("app:stop"));
        return true;
    case CommandApply::QuitApp:
        onPaletteAction(QStringLiteral("app:quit"));
        return true;
    case CommandApply::OpenSetup:
        onPaletteAction(QStringLiteral("app:configure-provider"));
        return true;
    default:
        return false;
    }
}

void MainWindow::seedCommandDialog(CommandHostDialog *dialog) { seedCommandHost(dialog); }

void MainWindow::wireCommandDialog(CommandHostDialog *host) {
    if (!host) return;
    connect(host, &CommandHostDialog::applyRequested, this,
            [this, host](const CommandApplyRequest &req) { applyCommandHost(host, req); });
    connect(host, &CommandHostDialog::refreshRequested, this, [this, host]() { seedCommandHost(host); });
    // Closing the dialog (Save, Cancel, Esc or the titlebar X) drops any
    // pending apply state so a late quiet result can never resurrect it.
    connect(host, &QDialog::finished, this, [this, host](int) {
        if (m_commandUi != host) return;
        m_commandUi.clear();
        m_commandUiWait = CommandUiWait::None;
        m_commandUiQuietTokens.clear();
        m_pendingQuietLines.clear();
        m_pendingConfigId.clear();
        m_pendingPersistLine.clear();
        m_pendingPersistAsHermesDefault = false;
        m_pendingPersistValue.clear();
        m_pendingKeepOpen = false;
        m_waitingSessionForCommand = false;
    });
    seedCommandHost(host);
}

void MainWindow::seedCommandHost(CommandHostDialog *dialog) {
    if (!dialog) return;
    if (dialog->plan().name == QLatin1String("queue")) {
        QList<CommandPickerItem> items;
        for (const QString &p : qAsConst(m_promptQueue)) items.push_back({p, p, QString(), QString()});
        dialog->setLiveItems(items, true);
        if (auto *live = dynamic_cast<LivePanelHost *>(dialog->host())) {
            live->setStatusText(m_promptQueue.isEmpty()
                ? tr("Nothing queued. Add prompts here and Consiglio sends them one at a time, "
                     "each after the current turn finishes.")
                : tr("%n prompt(s) waiting. Each is sent after the current turn finishes.", nullptr,
                     m_promptQueue.size()));
        }
        return;
    }
    if (dialog->plan().name == QLatin1String("resume")) {
        m_commandUi = dialog;
        dialog->setBusy(true);
        refreshSessionList();
        return;
    }
    const QStringList seeds = CommandUi::seedCommands(dialog->plan());
    if (seeds.isEmpty()) return;
    if (!m_client->isReady()) {
        dialog->setBodyText(tr("Connect to Hermes to load this report."));
        return;
    }
    m_commandUi = dialog;
    m_pendingQuietLines = seeds.mid(1);
    m_commandUiWait = CommandUiWait::Seed;
    dialog->setBusy(true);
    if (const int token = m_client->runQuietCommand(seeds.first())) {
        m_commandUiQuietTokens.insert(token);
    } else {
        dialog->setBusy(false);
        dialog->setError(tr("Couldn't ask Hermes for that just now."));
        m_commandUiWait = CommandUiWait::None;
        m_pendingQuietLines.clear();
    }
}

void MainWindow::applyCommandHost(CommandHostDialog *dialog, const CommandApplyRequest &request) {
    if (!dialog) return;
    dialog->beginApply();
    m_commandUi = dialog;
    if (request.method == CommandApply::QuietCommand
        && dialog->plan().name == QLatin1String("steer")) {
        // /steer only makes sense during a live turn. Idle Hermes rewrites it
        // into a hidden plain prompt (new turn, tools, new internal session),
        // so never send it unless a turn is actually running.
        if (!m_busy && !(m_client && m_client->isBusy())) {
            const QString msg = tr("No active turn to steer.");
            if (m_chat) m_chat->appendNotice(msg, ChatBlock::Warning);
            showToast(msg, 5000);
            dialog->endApply(true);
            return;
        }
    }
    if (request.method == CommandApply::NewSession) {
        startNewSession();
        dialog->endApply(true);
        return;
    }
    if (request.method == CommandApply::ResumeSession) {
        const QString id = request.value;
        const QString dir = request.sessionCwd.isEmpty() ? cwd() : request.sessionCwd;
        if (id.isEmpty()) {
            dialog->endApply(false, tr("Pick a session to resume."));
            return;
        }
        dialog->endApply(true);
        resumeInNewTab(id, dir);
        return;
    }
    if (request.method == CommandApply::ClientQueue) {
        m_promptQueue = request.quietLines;
        dialog->endApply(true);
        if (m_promptQueue.isEmpty()) showToast(tr("Queue cleared."));
        else showToast(tr("%n prompt(s) queued.", nullptr, m_promptQueue.size()));
        pumpPromptQueue();
        return;
    }
    if (request.method == CommandApply::ForkSession && m_client->canForkSessions()) {
        if (m_busy || m_client->isBusy()) {
            dialog->endApply(false, tr("Wait for the current turn to finish, then branch."));
            return;
        }
        m_forkDialog = dialog;
        m_forkTitle = request.value.trimmed();
        m_forkStay = request.stayHere;
        if (m_client->forkSession(m_client->sessionCwd())) return;
        m_forkDialog.clear();
        m_forkTitle.clear();
        dialog->endApply(false, tr("Couldn't branch this session right now."));
        return;
    }
    // ForkSession on an agent without session/fork: the quiet /branch below.
    if (request.method == CommandApply::ExportConversation) {
        QString path, error;
        if (exportConversation(request.saveFormat, request.saveFilename, request.saveRedact, &path, &error)) {
            dialog->endApply(true);
            showToast(tr("Conversation exported to %1").arg(QDir::toNativeSeparators(path)), 8000);
        } else {
            dialog->endApply(false, error.isEmpty() ? tr("Couldn't export the conversation.") : error);
        }
        return;
    }
    if (request.method == CommandApply::HermesCli) {
        runCommandCli(dialog, request);
        return;
    }
    if (request.method == CommandApply::SendPrompt) {
        const QString line = request.quietLine.isEmpty()
            ? (request.quietLines.isEmpty() ? QString() : request.quietLines.first())
            : request.quietLine;
        if (line.isEmpty()) {
            dialog->endApply(false, tr("Enter the text to send."));
            return;
        }
        dialog->endApply(true);
        runCommand(line);
        return;
    }
    if (request.method == CommandApply::ConfigOption) {
        QString id = request.configId;
        if (id.isEmpty()) {
            for (const auto &o : m_client->configOptions()) {
                if (o.category == dialog->plan().configCategory || o.id == dialog->plan().name) {
                    id = o.id;
                    break;
                }
            }
        }
        bool have = false;
        for (const auto &o : m_client->configOptions()) if (o.id == id) have = true;
        QString previous;
        for (const auto &o : m_client->configOptions())
            if (o.id == id) previous = o.currentValue;
        if (have && !id.isEmpty()) {
            if (previous == request.value) {
                if (request.persistAsHermesDefault) {
                    beginModelGlobalPersist(dialog, request.value);
                    return;
                }
                if (!request.persistLine.isEmpty()) {
                    if (const int token = m_client->runQuietCommand(request.persistLine)) {
                        m_commandUiQuietTokens.insert(token);
                        m_commandUiWait = CommandUiWait::Persist;
                        return;
                    }
                }
                dialog->endApply(true);
                return;
            }
            if (m_client->setConfigOption(id, request.value)) {
                m_pendingConfigId = id;
                m_pendingPersistLine = request.persistLine;
                m_pendingPersistAsHermesDefault = request.persistAsHermesDefault;
                m_pendingPersistValue = request.value;
                m_commandUiWait = CommandUiWait::Apply;
                return;
            }
        }
        // No matching ACP option (or the write was rejected locally): quiet slash.
    }
    QStringList lines = request.quietLines;
    if (lines.isEmpty() && !request.quietLine.isEmpty()) lines << request.quietLine;
    const bool steerApply = dialog->plan().name == QLatin1String("steer");
    if (lines.isEmpty()) {
        dialog->endApply(false, tr("Couldn't apply that change right now."));
        m_commandUiWait = CommandUiWait::None;
        m_pendingQuietLines.clear();
        m_pendingKeepOpen = false;
        return;
    }
    if (!m_client->isReady()) {
        // A persistent command like /approvals can be saved before session/new
        // has answered; start/wait for the session, then send it there.
        if (dialog->plan().name == QLatin1String("approvals") && m_client->isConnected()) {
            m_pendingQuietLines = lines;
            m_pendingKeepOpen = request.keepOpen;
            m_pendingReseedAfter = request.reseedAfter;
            m_pendingPersistLine = request.persistLine;
            m_commandUiWait = CommandUiWait::Apply;
            m_waitingSessionForCommand = true;
            dialog->setBusy(true);
            if (!m_opening) startSession(cwd());
            if (m_opening) return;
            m_waitingSessionForCommand = false;
            m_commandUiWait = CommandUiWait::None;
            m_pendingQuietLines.clear();
        }
        dialog->endApply(false, tr("Couldn't apply that change right now."));
        m_commandUiWait = CommandUiWait::None;
        m_pendingQuietLines.clear();
        m_pendingKeepOpen = false;
        return;
    }
    int applyToken = steerApply ? m_client->runSteerCommand(lines.first())
                                : m_client->runQuietCommand(lines.first());
    if (!applyToken) {
        dialog->endApply(false, tr("Couldn't apply that change right now."));
        m_commandUiWait = CommandUiWait::None;
        m_pendingQuietLines.clear();
        m_pendingKeepOpen = false;
        return;
    }
    m_commandUiQuietTokens.insert(applyToken);
    m_pendingQuietLines = lines.mid(1);
    m_pendingKeepOpen = request.keepOpen;
    m_pendingReseedAfter = request.reseedAfter;
    m_pendingPersistLine = request.persistLine;
    m_pendingPersistAsHermesDefault = request.persistAsHermesDefault;
    m_pendingPersistValue = request.value;
    m_commandUiWait = CommandUiWait::Apply;
}

bool MainWindow::beginModelGlobalPersist(CommandHostDialog *dialog, const QString &value) {
    if (!dialog) return false;
    if (m_client->isRemote() || !HostManager::active().isLocal()) {
        dialog->endApply(false, tr("Hermes runs on %1 — set its default there. No local config was changed; "
                                   "this session's model switch is unchanged.")
                                   .arg(HostManager::active().displayName()));
        return false;
    }
    const ModelRef ref = ProviderState::instance().parseChoice(value);
    if (!ref.valid) {
        dialog->endApply(false, tr("Pick a valid model before saving the Hermes default for new sessions."));
        return false;
    }
    m_commandUi = dialog;
    m_commandUiWait = CommandUiWait::ModelGlobal;
    QPointer<CommandHostDialog> guard(dialog);
    ProviderState::instance().applyHermesDefault(ref, QStringLiteral("model-dialog"), dialog,
        [this, guard, ref](const HermesConfig::Result &r) {
            if (!guard) return;
            if (m_commandUiWait == CommandUiWait::ModelGlobal) m_commandUiWait = CommandUiWait::None;
            if (r.outcome == HermesConfig::Outcome::Cancelled) {
                showToast(tr("Nothing was changed — the Hermes default for new sessions is unchanged."));
                guard->endApply(true);
            } else if (r.outcome == HermesConfig::Outcome::Failed) {
                guard->endApply(false, r.error);
            } else {
                if (r.outcome == HermesConfig::Outcome::Unchanged)
                    showToast(tr("Hermes default for new sessions already uses %1.").arg(ref.modelId));
                guard->endApply(true);
            }
        });
    return true;
}

bool MainWindow::exportConversation(const QString &format, const QString &filename, bool redact,
                                    QString *path, QString *error) const {
    if (path) path->clear();
    const auto fail = [error](const QString &msg) {
        if (error) *error = msg;
        return false;
    };
    QString fmt = format.trimmed().toLower();
    if (fmt == QLatin1String("markdown")) fmt = QStringLiteral("md");
    if (fmt == QLatin1String("text")) fmt = QStringLiteral("txt");
    QString ext;
    if (fmt == QLatin1String("md")) ext = QStringLiteral("md");
    else if (fmt == QLatin1String("json")) ext = QStringLiteral("json");
    else if (fmt == QLatin1String("html")) ext = QStringLiteral("html");
    else if (fmt == QLatin1String("txt")) ext = QStringLiteral("txt");
    else return fail(tr("Unsupported export format: %1").arg(format));

    auto shared = activeTabShared();
    const ChatPane *chatPane = shared && shared->chat ? shared->chat : m_chat;
    if (!chatPane) return fail(tr("No conversation is open to export."));
    const QString sessionId = shared && shared->client ? shared->client->sessionId() : QString();
    const QString title = shared ? shared->title : QString();
    const QString workspace = shared && !shared->cwd.isEmpty() ? shared->cwd : cwd();
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    const auto clean = [redact](const QString &text) {
        return redact ? ui::maskSecrets(text) : text;
    };

    struct Entry {
        QString role;
        QString text;
        QString status;
        QString output;
    };
    QList<Entry> entries;
    for (const ChatBlock *b : chatPane->blocks()) {
        if (!b) continue;
        Entry e;
        switch (b->kind()) {
            case ChatBlock::User: e.role = QStringLiteral("user"); break;
            case ChatBlock::Agent: e.role = QStringLiteral("assistant"); break;
            case ChatBlock::Thinking: e.role = QStringLiteral("thinking"); break;
            case ChatBlock::Tool:
                e.role = QStringLiteral("tool");
                e.status = b->toolStatus();
                e.output = clean(b->toolOutput());
                break;
            case ChatBlock::Notice: e.role = QStringLiteral("notice"); break;
        }
        e.text = clean(b->plainText());
        if (e.text.trimmed().isEmpty() && e.output.trimmed().isEmpty() && e.role != QLatin1String("assistant"))
            continue;
        entries.append(e);
    }

    QString content;
    if (fmt == QLatin1String("json")) {
        QJsonObject root;
        root[QStringLiteral("format")] = QStringLiteral("consiglio-conversation-v1");
        root[QStringLiteral("sessionId")] = clean(sessionId);
        root[QStringLiteral("title")] = clean(title);
        root[QStringLiteral("workspace")] = clean(workspace);
        root[QStringLiteral("exportedAt")] = stamp;
        root[QStringLiteral("redacted")] = redact;
        QJsonArray messages;
        for (const Entry &e : entries) {
            QJsonObject m;
            m[QStringLiteral("role")] = e.role;
            m[QStringLiteral("text")] = e.text;
            if (e.role == QLatin1String("tool")) {
                m[QStringLiteral("status")] = e.status;
                m[QStringLiteral("output")] = e.output;
            }
            messages.append(m);
        }
        root[QStringLiteral("messages")] = messages;
        content = QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
    } else if (fmt == QLatin1String("html")) {
        QString h;
        h += QStringLiteral("<!doctype html>\n<html><head><meta charset=\"utf-8\"><title>%1</title></head><body>\n")
                 .arg(clean(title.isEmpty() ? tr("Conversation") : title).toHtmlEscaped());
        h += QStringLiteral("<h1>%1</h1>\n").arg(tr("Conversation").toHtmlEscaped());
        h += QStringLiteral("<p>Session: %1<br>Workspace: %2<br>Exported: %3</p>\n")
                 .arg(clean(sessionId).toHtmlEscaped(), clean(workspace).toHtmlEscaped(), stamp.toHtmlEscaped());
        for (const Entry &e : entries) {
            QString label = e.role;
            if (e.role == QLatin1String("user")) label = tr("You");
            else if (e.role == QLatin1String("assistant")) label = tr("Hermes");
            else if (e.role == QLatin1String("thinking")) label = tr("Thinking");
            else if (e.role == QLatin1String("tool")) label = tr("Tool");
            else if (e.role == QLatin1String("notice")) label = tr("Notice");
            h += QStringLiteral("<h2>%1</h2>\n<pre style=\"white-space: pre-wrap\">%2</pre>\n")
                     .arg(label.toHtmlEscaped(), e.text.toHtmlEscaped());
            if (!e.output.isEmpty())
                h += QStringLiteral("<pre style=\"white-space: pre-wrap\">%1</pre>\n").arg(e.output.toHtmlEscaped());
        }
        h += QStringLiteral("</body></html>\n");
        content = h;
    } else if (fmt == QLatin1String("txt")) {
        QString t;
        t += tr("Conversation") + QLatin1Char('\n');
        if (!sessionId.isEmpty()) t += tr("Session: %1\n").arg(sessionId);
        if (!workspace.isEmpty()) t += tr("Workspace: %1\n").arg(workspace);
        t += tr("Exported: %1\n").arg(stamp);
        for (const Entry &e : entries) {
            QString label = e.role;
            if (e.role == QLatin1String("user")) label = tr("You");
            else if (e.role == QLatin1String("assistant")) label = tr("Hermes");
            else if (e.role == QLatin1String("thinking")) label = tr("Thinking");
            else if (e.role == QLatin1String("tool")) label = tr("Tool");
            else if (e.role == QLatin1String("notice")) label = tr("Notice");
            t += QStringLiteral("\n[%1]\n").arg(label);
            if (!e.text.isEmpty()) t += e.text + QLatin1Char('\n');
            if (!e.output.isEmpty()) t += e.output + QLatin1Char('\n');
        }
        content = t;
    } else {
        QString md;
        md += QStringLiteral("# %1\n\n").arg(tr("Conversation"));
        if (!title.isEmpty()) md += QStringLiteral("**Title:** %1\n\n").arg(clean(title));
        if (!sessionId.isEmpty()) md += QStringLiteral("**Session:** `%1`\n\n").arg(clean(sessionId));
        if (!workspace.isEmpty()) md += QStringLiteral("**Workspace:** `%1`\n\n").arg(clean(workspace));
        md += QStringLiteral("**Exported:** %1\n\n").arg(stamp);
        for (const Entry &e : entries) {
            QString label = e.role;
            if (e.role == QLatin1String("user")) label = tr("You");
            else if (e.role == QLatin1String("assistant")) label = tr("Hermes");
            else if (e.role == QLatin1String("thinking")) label = tr("Thinking");
            else if (e.role == QLatin1String("tool")) label = tr("Tool");
            else if (e.role == QLatin1String("notice")) label = tr("Notice");
            md += QStringLiteral("## %1\n\n").arg(label);
            if (!e.text.trimmed().isEmpty()) md += e.text.trimmed() + QStringLiteral("\n\n");
            if (e.role == QLatin1String("tool") && !e.output.trimmed().isEmpty()) {
                md += QStringLiteral("```\n") + e.output.trimmed() + QStringLiteral("\n```\n\n");
            }
        }
        content = md;
    }

    QString name = filename.trimmed();
    if (name.startsWith(QStringLiteral("~/")))
        name = QDir::homePath() + name.mid(1);
    if (name.isEmpty())
        name = QStringLiteral("consiglio-conversation-%1.%2")
                   .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")), ext);
    else if (QFileInfo(name).suffix().isEmpty())
        name += QLatin1Char('.') + ext;
    QString target = QFileInfo(name).isRelative() ? QDir(workspace).filePath(name) : name;
    target = QDir::cleanPath(target);
    if (QFileInfo(target).isDir())
        return fail(tr("Can't export to a folder: %1").arg(QDir::toNativeSeparators(target)));

    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(tr("Couldn't write %1: %2").arg(QDir::toNativeSeparators(target), file.errorString()));
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size()) {
        const QString why = file.errorString();
        file.cancelWriting();
        return fail(tr("Couldn't write %1: %2").arg(QDir::toNativeSeparators(target), why));
    }
    if (!file.commit())
        return fail(tr("Couldn't write %1: %2").arg(QDir::toNativeSeparators(target), file.errorString()));
    if (path) *path = QFileInfo(target).absoluteFilePath();
    return true;
}

void MainWindow::finishCommandHostQuiet(const QString &command, const QString &output, bool ok) {
    CommandHostDialog *dialog = m_commandUi;
    if (!dialog) {
        m_commandUiWait = CommandUiWait::None;
        m_pendingQuietLines.clear();
        m_pendingKeepOpen = false;
        return;
    }
    auto commandName = [](QString line) {
        line = line.trimmed();
        if (line.startsWith(QLatin1Char('/'))) line.remove(0, 1);
        return line.section(QLatin1Char(' '), 0, 0).toLower();
    };
    auto ingest = [&](const QString &line, const QString &text) {
        const QString name = commandName(line);
        if (dialog->plan().archetype == CommandArchetype::LivePanel) {
            dialog->ingestReport(name, text);
            return;
        }
        if (dialog->host()) {
            dialog->host()->seedReport(text);
            return;
        }
        if (dialog->plan().archetype == CommandArchetype::Info
            || dialog->plan().name == QLatin1String("tools")) {
            dialog->setBodyText(text);
        }
    };
    auto runNextQuiet = [&](CommandUiWait stay) -> bool {
        if (m_pendingQuietLines.isEmpty()) return false;
        const QString next = m_pendingQuietLines.takeFirst();
        const int token = m_client->runQuietCommand(next);
        if (!token) {
            m_pendingQuietLines.clear();
            return false;
        }
        m_commandUiQuietTokens.insert(token);
        m_commandUiWait = stay;
        dialog->setBusy(true);
        return true;
    };

    // A reply can be a refusal dressed as a normal answer (Hermes 0.23 sends
    // "/x is not available on the shared gateway yet" as end_turn text).
    QString refusal;
    if (ok) {
        refusal = CommandUi::refusalOf(output, m_commandUiWait == CommandUiWait::Seed);
        if (!refusal.isEmpty()) ok = false;
    }
    const QString failure = !refusal.isEmpty() ? refusal : output.trimmed();

    if (m_commandUiWait == CommandUiWait::Seed) {
        if (!ok) {
            m_pendingQuietLines.clear();
            dialog->setBusy(false);
            m_commandUiWait = CommandUiWait::None;
            dialog->setError(failure.isEmpty() ? tr("Hermes didn't answer that command.") : failure);
            // An Info-style report still shows the reply (the banner says why).
            if (!refusal.isEmpty() && dialog->plan().archetype == CommandArchetype::Info)
                dialog->setBodyText(refusal);
            return;
        }
        dialog->clearError();
        ingest(command, output);
        if (runNextQuiet(CommandUiWait::Seed)) return;
        dialog->setBusy(false);
        m_commandUiWait = CommandUiWait::None;
        return;
    }
    if (m_commandUiWait == CommandUiWait::Persist) {
        m_commandUiWait = CommandUiWait::None;
        m_pendingPersistLine.clear();
        if (!ok) {
            showToast(failure.isEmpty()
                ? tr("The session model was updated, but saving the Hermes default for new sessions didn't work.")
                : tr("The session model was updated, but saving the Hermes default for new sessions didn't work: %1")
                      .arg(failure),
                8000);
        } else if (command.trimmed().startsWith(QLatin1String("/model"))
                   && command.contains(QLatin1String("--global"))) {
            // /model --global made a Hermes-default change: same propagation
            // as every other global apply (panels refresh, new session if idle).
            ProviderState::instance().reloadAndNotifyApplied(QStringLiteral("model-global"), this);
        }
        if (m_pendingKeepOpen) {
            m_pendingKeepOpen = false;
            dialog->releaseApply();
            if (m_pendingReseedAfter) seedCommandHost(dialog);
            return;
        }
        dialog->endApply(true);
        return;
    }
    if (m_commandUiWait != CommandUiWait::Apply) return;
    if (dialog->compressPreviewOnly()) {
        m_commandUiWait = CommandUiWait::None;
        dialog->releaseApply();
        if (ok) dialog->setBodyText(output.isEmpty() ? tr("Nothing to preview.") : output);
        else dialog->setError(failure.isEmpty() ? tr("Preview failed.") : failure);
        return;
    }
    if (!ok) {
        m_pendingQuietLines.clear();
        m_pendingKeepOpen = false;
        m_commandUiWait = CommandUiWait::None;
        m_pendingPersistAsHermesDefault = false;
        m_pendingPersistValue.clear();
        dialog->endApply(false, failure.isEmpty() ? tr("Hermes couldn't run that command.") : failure);
        return;
    }
    const QString appliedName = commandName(command);
    if (appliedName == QLatin1String("undo") && m_chat) {
        static const QRegularExpression undoRe(QStringLiteral("^/undo(?:\\s+(\\d+))?"),
                                               QRegularExpression::CaseInsensitiveOption);
        const auto m = undoRe.match(command.trimmed());
        const int n = (m.hasMatch() && !m.captured(1).isEmpty()) ? qMax(1, m.captured(1).toInt()) : 1;
        m_chat->undoExchanges(n);
    } else if (appliedName == QLatin1String("retry") && m_chat) {
        const QString reply = output.trimmed();
        m_chat->appendNotice(tr("Retried the last message."), ChatBlock::Info);
        if (!reply.isEmpty()) m_chat->appendAgentReply(reply);
        if (!m_busy) m_chat->setBusy(false);
    } else if (appliedName == QLatin1String("compress") && m_chat) {
        const QString result = output.trimmed().isEmpty() ? tr("Context compressed.") : output.trimmed();
        m_chat->appendNotice(result, ChatBlock::Success);
        if (!m_busy) m_chat->setBusy(false);
    } else if (appliedName == QLatin1String("steer") && m_chat) {
        const QString result = output.trimmed().isEmpty()
            ? tr("Guidance sent to the active turn.") : output.trimmed();
        m_chat->appendNotice(result, ChatBlock::Info);
    }
    ingest(command, output);
    if (runNextQuiet(CommandUiWait::Apply)) return;
    if (m_pendingPersistAsHermesDefault && !m_pendingPersistValue.isEmpty()) {
        const QString v = m_pendingPersistValue;
        m_commandUiWait = CommandUiWait::None;
        m_pendingPersistLine.clear();
        m_pendingPersistAsHermesDefault = false;
        m_pendingPersistValue.clear();
        m_pendingKeepOpen = false;
        beginModelGlobalPersist(dialog, v);
        return;
    }
    if (!m_pendingPersistLine.isEmpty()) {
        if (const int token = m_client->runQuietCommand(m_pendingPersistLine)) {
            m_commandUiQuietTokens.insert(token);
            m_commandUiWait = CommandUiWait::Persist;
            return;
        }
    }
    m_commandUiWait = CommandUiWait::None;
    m_pendingPersistLine.clear();
    m_pendingPersistAsHermesDefault = false;
    m_pendingPersistValue.clear();
    if (m_pendingKeepOpen) {
        const bool reseed = m_pendingReseedAfter;
        m_pendingKeepOpen = false;
        dialog->releaseApply();
        if (reseed) seedCommandHost(dialog);
        return;
    }
    dialog->endApply(true);
}


void MainWindow::runCommandCli(CommandHostDialog *dialog, const CommandApplyRequest &request) {
    if (!dialog) return;
    if (!HostManager::active().isLocal() || m_client->isRemote()) {
        dialog->endApply(false, tr("This runs the hermes command-line tool on this computer, which "
                                   "can't reach a Hermes on another machine."));
        return;
    }
    if (request.cliArgs.size() < 2 || request.cliArgs.contains(QString())) {
        dialog->endApply(false, tr("Fill in the required fields first."));
        return;
    }
    QPointer<CommandHostDialog> guard(dialog);
    const QString kind = request.cliKind;
    const QStringList args = request.cliArgs;
    const int timeout = kind == QLatin1String("skills-install") ? 300000 : 120000;
    // The hermes this window connected with (a chosen path, the test fake), not
    // whatever else is on PATH.
    const QString exe = !m_client->resolvedExecutable().isEmpty() ? m_client->resolvedExecutable()
                      : (!m_executable.isEmpty() ? m_executable : HermesCli::executable());
    HermesCli::runOn(exe, args, dialog, [this, guard, kind, args](int code, const QString &rawOut) {
        CommandHostDialog *d = guard.data();
        if (!d) return;
        // Drop launcher chatter before the real output.
        QStringList kept;
        for (const QString &l : rawOut.split(QLatin1Char('\n'))) {
            const QString t = l.trimmed();
            if (t.startsWith(QLatin1String("hermes: preparing")) || t.startsWith(QLatin1String("Preparing the isolated"))
                || t.startsWith(QString::fromUtf8("\u2192 Installing")) || t.startsWith(QString::fromUtf8("\u2713 Installing")))
                continue;
            kept << l;
        }
        const QString out = kept.join(QLatin1Char('\n')).trimmed();
        const bool ok = code == 0 && !out.startsWith(QLatin1String("Error")) && !out.contains(QLatin1String("\nError:"));
        auto *skills = dynamic_cast<SkillsHost *>(d->host());
        if (kind.startsWith(QLatin1String("skills-"))) {
            if (!skills) { d->endApply(ok); return; }
            if (!ok) {
                d->endApply(false, out.isEmpty() ? tr("The hermes skills command failed.") : out.left(600));
                return;
            }
            if (kind == QLatin1String("skills-search") && args.contains(QStringLiteral("--json"))) {
                QList<CommandPickerItem> results;
                const int start = out.indexOf(QLatin1Char('['));
                const int end = out.lastIndexOf(QLatin1Char(']'));
                const QJsonDocument doc = (start >= 0 && end > start)
                    ? QJsonDocument::fromJson(out.mid(start, end - start + 1).toUtf8()) : QJsonDocument();
                for (const auto &v : doc.array()) {
                    const QJsonObject o = v.toObject();
                    CommandPickerItem it;
                    it.value = o.value("identifier").toString(o.value("name").toString());
                    it.name = o.value("name").toString(it.value);
                    it.description = o.value("description").toString();
                    it.group = o.value("source").toString();
                    if (!it.value.isEmpty()) results << it;
                }
                skills->showSearchResults(results, results.isEmpty()
                    ? tr("No skills matched. Try other words.")
                    : tr("%n skill(s) found. Select one to inspect or install it.", nullptr, results.size()));
            } else if (kind == QLatin1String("skills-install")) {
                skills->showCliOutput(out, tr("Installed. New skills load in new sessions."));
                showToast(tr("Skill installed."));
            } else {
                skills->showCliOutput(out);
            }
            d->releaseApply();
            return;
        }
        if (!ok) {
            d->endApply(false, out.isEmpty() ? tr("The hermes profile command failed.") : out.left(600));
            return;
        }
        showToast(kind == QLatin1String("profile-import") ? tr("Profile imported.") : tr("Profile exported."), 5000);
        d->endApply(true);
    }, timeout);
}

HermesSetupDialog *MainWindow::openHermesSetup() {
    if (m_setupDialog) { m_setupDialog->raise(); m_setupDialog->activateWindow(); return m_setupDialog; }
    if (!HostManager::active().isLocal()) {
        showToast(tr("Hermes runs on %1 — install it there, or switch to This Mac/PC in Settings → Connection.")
                      .arg(HostManager::active().displayName()), 7000);
        openSettings(QStringLiteral("connection"));
        return nullptr;
    }
    const auto env = HermesSetup::Environment::current();
    auto *dlg = new HermesSetupDialog(env, HermesSetup::detect(env), this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowModality(Qt::WindowModal);
    connect(dlg, &QDialog::finished, this, [this, dlg](int) {
        const HermesSetup::Choice choice = dlg->savedChoice();
        if (dlg->installedNow()) m_offerProviderSetup = true;
        if (choice != HermesSetup::Choice::None && choice != HermesSetup::Choice::Skipped) {
            // The setup chose how to find hermes; an executable named on the
            // command line no longer applies.
            m_executable.clear();
            HermesCli::setRunExecutable(QString());
            if (m_conn == Conn::Failed || !m_client->isConnected()) connectToHermes();
            else onPaletteAction(QStringLiteral("app:restart"));
        }
        updateUiState();
    });
    m_setupDialog = dlg;
    dlg->open();
    return dlg;
}

void MainWindow::pumpPromptQueue() {
    if (m_promptQueue.isEmpty() || m_conn != Conn::Connected || m_opening) return;
    if (m_busy || m_client->isBusy()) return;   // onTurnCompleted pumps again
    sendOrQueue(m_promptQueue.takeFirst(), true);
}

SettingsDialog *MainWindow::openSettings(const QString &page) {
    if (!m_settings) {
        auto *dlg = new SettingsDialog(m_client, &m_fonts, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setShortcuts(shortcutList());
        connect(dlg, &SettingsDialog::restartRequested, this, [this]() { onPaletteAction(QStringLiteral("app:restart")); });
        connect(dlg, &SettingsDialog::autoRestartChanged, this, [this](bool on) {
            for (const auto &tab : qAsConst(m_tabs))
                if (tab && tab->client) tab->client->setAutoRestart(on);
        });
        connect(dlg, &SettingsDialog::executableChanged, this, [this]() {
            const bool local = HostManager::active().isLocal();
            if (local) {
                const QString exe = currentLocalExecutable();
                m_launchExe = exe;
                for (const auto &tab : qAsConst(m_tabs))
                    if (tab && tab->client && !tab->client->isRemote())
                        tab->client->setRequestedExecutable(exe);
            }
            if (m_conn == Conn::Failed) connectToHermes();
            else showToast(tr("The new Hermes executable is used the next time the agent restarts."), 6000);
        });
        connect(dlg, &SettingsDialog::connectionChanged, this, [this]() {
            ProviderState::instance().refreshHost();
            if (m_conn == Conn::Failed || !m_client->isConnected()) connectToHermes();
            else showToast(tr("The connection setting is used the next time the agent restarts."), 6000);
        });
        connect(dlg, &SettingsDialog::spellCheckChanged, this, [this](bool on) {
            for (const auto &tab : qAsConst(m_tabs)) {
                if (!tab || !tab->chat) continue;
                if (SpellChecker *checker = tab->chat->spellChecker()) checker->applyEnabled(on);
                if (SpellHighlighter *highlighter = tab->chat->spellHighlighter()) {
                    highlighter->setEnabled(on);
                    highlighter->refresh();
                }
            }
        });
        connect(dlg, &SettingsDialog::providerChanged, this, &MainWindow::providerApplied);
        connect(dlg, &SettingsDialog::configRestored, this, &MainWindow::configRestored);
        m_settings = dlg;
    }
    if (!page.isEmpty()) m_settings->showPage(page);
    m_settings->show();
    m_settings->raise();
    m_settings->activateWindow();
    return m_settings;
}

// ─── Sessions ─────────────────────────────────────────────────────────────

QString MainWindow::cwd() const {
    if (!m_cwd.isEmpty()) return m_cwd;
    const QString ws = m_rail ? m_rail->workspace() : QString();
    return ws.isEmpty() ? QDir::homePath() : ws;
}

void MainWindow::startNewSession() {
    if (m_conn != Conn::Connected) { showToast(tr("Hermes isn't connected yet.")); return; }
    if (auto *t = activeTab(); t && isPristine(t)) {
        startSession(cwd());
        return;
    }
    newTab();
}

void MainWindow::startSession(const QString &dir) {
    if (m_conn != Conn::Connected) { showToast(tr("Hermes isn't connected yet.")); return; }
    if (!m_client || !m_chat) return;
    if (m_busy) m_client->cancelTurn();
    m_chat->clearConversation();
    m_cwd = dir;
    m_sessionTitle.clear();
    m_turnError = false;
    m_turnErrorText.clear();
    m_opening = true;
    // A new session starts with fresh status metrics: do not carry the previous
    // session's context bar, trend, duration, token counts or per-tab snapshot
    // into the new conversation (simulated-user coherence finding).
    clearContextDisplay();
    m_turnStartMs = 0;
    if (m_turnTimer) m_turnTimer->stop();
    if (m_timerLabel) m_timerLabel->setText(QStringLiteral("0:00"));
    if (m_tokensLabel) {
        m_tokensLabel->clear();
        m_tokensLabel->setToolTip(QString());
    }
    if (auto *t = activeTab()) {
        t->everOpened = true;
        t->title.clear();
        t->cwd = dir;
        t->error = false;
        t->errorMessage.clear();
        t->contextUsed = 0;
        t->contextSize = 0;
        t->tokensText.clear();
        t->tokensTip.clear();
        t->turnStartMs = 0;
    }
    if (!m_client->newSession(dir)) {
        m_opening = false;
        showToast(tr("Couldn't start a session."));
    }
    updateUiState();
}

void MainWindow::resumeSession(const QString &sessionId, const QString &dir, const QString &knownTitle) {
    if (m_conn != Conn::Connected) { showToast(tr("Hermes isn't connected yet.")); return; }
    if (!m_client || !m_chat) return;
    if (m_busy) m_client->cancelTurn();
    m_chat->clearConversation();
    m_cwd = dir.isEmpty() ? cwd() : dir;
    const QString title = !knownTitle.isEmpty() ? knownTitle : m_sessionTitles.value(sessionId);
    m_sessionTitle = title;
    m_turnError = false;
    m_turnErrorText.clear();
    m_opening = true;
    clearContextDisplay();
    m_turnStartMs = 0;
    if (m_turnTimer) m_turnTimer->stop();
    if (m_timerLabel) m_timerLabel->setText(QStringLiteral("0:00"));
    if (m_tokensLabel) {
        m_tokensLabel->clear();
        m_tokensLabel->setToolTip(QString());
    }
    if (auto *t = activeTab()) {
        t->everOpened = true;
        t->title = title;
        t->resumeTitle = title;
        t->cwd = m_cwd;
        t->error = false;
        t->errorMessage.clear();
        t->contextUsed = 0;
        t->contextSize = 0;
        t->tokensText.clear();
        t->tokensTip.clear();
        t->turnStartMs = 0;
        updateTabChrome(t);
    }
    if (!m_client->resumeSession(sessionId, m_cwd)) {
        m_opening = false;
        showToast(tr("Couldn't reopen that session."));
    }
    updateUiState();
}

void MainWindow::stopSession() {
    if (!m_client) return;
    if (m_busy) endTurnUi();
    m_client->stopSession();
    setActive(false);
    rebuildConfigCombos();
    updateUiState();
    refreshSessionList();
}

void MainWindow::refreshSessionList() {
    if (m_client && m_client->isConnected()) m_client->listSessions(m_cwd);
}

void MainWindow::setActive(bool active) {
    m_active = active;
    if (m_rail) {
        m_rail->setSessionActive(active, m_sessionTitle.isEmpty() ? tr("New session") : m_sessionTitle,
                                 active && m_client ? m_client->sessionCwd() : QString(),
                                 active && m_client ? m_client->sessionId() : QString());
    }
    if (auto *t = activeTab()) {
        t->active = active;
        t->title = m_sessionTitle;
        updateTabChrome(t);
    }
}

void MainWindow::onSessionStarted(const QString &dir) {
    const QString target = !dir.isEmpty() ? dir : cwd();
    if (!dir.isEmpty() && dir != m_cwd) {
        m_cwd = dir;
        QSettings().setValue(QStringLiteral("session/workspace"), dir);
    }
    if (auto *cur = activeTab(); cur && isPristine(cur)) startSession(target);
    else {
        auto tab = createTab(target);
        tab->pendingOpen = 1;
        tab->pendingCwd = target;
        const int idx = indexOfTab(tab.get());
        activateTab(idx);
        m_conn = Conn::Connecting;
        m_connError.clear();
        loadTabState(tab.get());
        updateUiState();
        startTabClient(tab);
    }
}

void MainWindow::onStopRequested() { stopSession(); }

void MainWindow::onResumeRequested(const QString &sessionId, const QString &dir) { resumeInNewTab(sessionId, dir); }

bool MainWindow::openDialogForTypedCommand(const QString &text) {
    // Bug 013: a "/command" typed, pasted or recalled in the composer, or sent
    // from the Command console, opens that command's dialog when it has one.
    const QString t = text.trimmed();
    if (!t.startsWith(QLatin1Char('/')) || t.size() < 2) return false;
    const QString name = t.mid(1).section(QRegularExpression(QStringLiteral("\\s")), 0, 0).toLower();
    if (name.isEmpty() || name.contains(QLatin1Char('/'))) return false;   // a path, not a command
    const CommandPlan plan = CommandUi::planFor(name);
    if (!CommandUi::isAppLink(name) && (!CommandUi::hasNativeUi(name) || plan.name.isEmpty())) return false;
    if (plan.name == QLatin1String("queue") || plan.name == QLatin1String("steer")) {
        // Over ACP these submit their argument as the next prompt; with an
        // argument, keep that meaning.
        if (!t.mid(1).section(QRegularExpression(QStringLiteral("\\s")), 1).trimmed().isEmpty()) return false;
    }
    const QString args = t.mid(1).section(QRegularExpression(QStringLiteral("\\s")), 1).trimmed();
    QTimer::singleShot(0, this, [this, name, args]() { triggerCommand(name, args); });
    return true;
}

void MainWindow::onPromptSubmitted(const QString &raw) {
    const QString text = raw.trimmed();
    if (text.isEmpty()) return;
    if (m_conn != Conn::Connected) { showToast(tr("Hermes isn't connected yet.")); return; }
    if (openDialogForTypedCommand(text)) return;
    if (m_busy || m_client->isBusy()) { showToast(tr("Hermes is still answering — press Esc to stop it.")); return; }
    sendOrQueue(text, true);
}

// ─── Client events ────────────────────────────────────────────────────────

void MainWindow::onConnected() {
    m_conn = Conn::Connected;
    m_connError.clear();
    m_chat->hideBanner();
    checkProvider();
    refreshSessionList();
    updateUiState();
    rebuildPalette();
    if (!m_pendingPrompt.isEmpty() && !m_client->isReady() && !m_opening) startSession(cwd());
    // Just installed: the next step is a model. Open the connect-a-model dialog
    // by itself — it probes this computer and the LAN and fills the model list
    // — instead of leaving the user to find the banner.
    if (m_offerProviderSetup && !m_client->isRemote()) {
        QTimer::singleShot(300, this, [this]() {
            if (m_offerProviderSetup && m_conn == Conn::Connected && !m_providerDialog && !m_client->isRemote())
                openProviderSetup();
        });
    }
    maybeRestoreTabs();
    // A restored active tab is resumed right after this in onTabConnected();
    // apply its saved title/pickers state once it is ready.
}

void MainWindow::onSessionsListed(QList<AcpClient::SessionInfo> sessions) {
    for (const auto &s : sessions)
        if (!s.id.isEmpty()) m_sessionTitles.insert(s.id, s.title);
    if (m_commandUi && m_commandUi->plan().name == QLatin1String("resume")) {
        if (auto *host = dynamic_cast<ResumeHost *>(m_commandUi->host()))
            host->setSessions(sessions);
        else
            m_commandUi->setBusy(false);
    }
    m_rail->setSessions(sessions);
    m_sessionCount = sessions.size();
    m_recentMenu->clear();
    const QDateTime now = QDateTime::currentDateTime();
    int shown = 0;
    for (const auto &s : sessions) {
        if (s.id == m_client->sessionId()) continue;
        if (++shown > 12) break;
        const QString title = s.title.isEmpty() ? tr("Untitled session") : s.title;
        QString when;
        const QDateTime at = QDateTime::fromString(s.updatedAt, Qt::ISODate);
        if (at.isValid()) when = ui::relativeTime(at.toLocalTime(), now);
        QAction *a = m_recentMenu->addAction(when.isEmpty() ? title : QStringLiteral("%1\t%2").arg(title, when));
        a->setToolTip(s.cwd.isEmpty() ? title : QStringLiteral("%1 — %2").arg(title, s.cwd));
        a->setData(QStringList{s.id, s.cwd});
        const QString id = s.id, dir = s.cwd;
        connect(a, &QAction::triggered, this, [this, id, dir]() { resumeInNewTab(id, dir); });
    }
    if (shown == 0) {
        QAction *none = m_recentMenu->addAction(tr("No recent sessions"));
        none->setEnabled(false);
    }
    updateEmptyState();
}

void MainWindow::onReady() {
    m_opening = false;
    if (m_chat) m_chat->finishRestoreReplay();
    if (auto *t = activeTab()) {
        if (t->restoring && !t->resumeTitle.isEmpty()) {
            m_sessionTitle = t->resumeTitle;
            t->title = t->resumeTitle;
        } else if (!t->title.isEmpty() && m_sessionTitle.isEmpty()) {
            m_sessionTitle = t->title;
        }
    }
    setActive(true);
    SessionMetrics::instance().beginSession(m_client->sessionId());
    updateContextTrend();
    if (auto t = activeTabShared()) {
        applyRememberedConfig(t);
        ProviderState::instance().syncSession(t->client, QStringLiteral("session-ready"));
    }
    if (m_waitingSessionForCommand) {
        m_waitingSessionForCommand = false;
        if (m_commandUi && m_commandUiWait == CommandUiWait::Apply && !m_pendingQuietLines.isEmpty()) {
            const QString next = m_pendingQuietLines.takeFirst();
            if (const int token = m_client->runQuietCommand(next)) {
                m_commandUiQuietTokens.insert(token);
                m_commandUiWait = CommandUiWait::Apply;
                m_commandUi->setBusy(true);
            } else {
                m_commandUiWait = CommandUiWait::None;
                m_pendingQuietLines.clear();
                m_commandUi->endApply(false, tr("Couldn't apply that change right now."));
            }
        } else {
            m_commandUiWait = CommandUiWait::None;
            m_pendingQuietLines.clear();
        }
    }
    rebuildConfigCombos();
    startDiscovery(false);
    checkProvider();
    if (!m_pendingTitle.isEmpty()) {
        // A new branch: name it the way the Branch dialog asked.
        const QString title = m_pendingTitle;
        m_pendingTitle.clear();
        m_client->runQuietCommand(QStringLiteral("/title ") + title);
        m_sessionTitle = title;
        setActive(true);
    }
    if (!m_pendingPrompt.isEmpty()) {
        const QString text = m_pendingPrompt;
        const bool display = m_pendingDisplay;
        m_pendingPrompt.clear();
        sendOrQueue(text, display);
    }
    updateUiState();
    refreshSessionList();
    if (auto tab = activeTabShared(); tab && tab->restoring) handleRestoreSuccess(tab);
    else persistTabs();
}

void MainWindow::onError(const QString &message) {
    if (m_busy && !m_client->isBusy()) endTurnUi();
    if (!m_client->isConnected()) {
        m_conn = Conn::Failed;
        m_connError = message;
        m_opening = false;
        updateUiState();
    } else {
        showToast(message, 6000);
    }
}

void MainWindow::onMessageChunk(const QString &text) {
    static const QRegularExpression noProvider(QStringLiteral("not connected to any (AI )?provider"),
                                               QRegularExpression::CaseInsensitiveOption);
    if (!m_noProvider && text.contains(noProvider))
        QMetaObject::invokeMethod(this, [this]() { setNoProvider(true); }, Qt::QueuedConnection);
    m_chat->appendAgentChunk(text);
    m_streamedChars += text.length();
}

void MainWindow::onThoughtChunk(const QString &text) { m_chat->appendThoughtChunk(text); }

void MainWindow::onToolCallStarted(const QString &id, const QString &title, const QString &kind) {
    SessionMetrics::instance().noteToolCall();
    m_chat->addToolCall(id, title, kind);
}

void MainWindow::onToolCallUpdated(const QString &id, const QString &status, const QString &output) {
    m_chat->updateToolCall(id, status, output);
}

void MainWindow::updateContextDisplay(int used, int size) {
    if (!m_contextBar || size <= 0) return;
    const int pct = qBound(0, int((qint64(used) * 100) / size), 100);
    m_contextBar->setValue(pct);
    const char *level = pct >= 90 ? "danger" : pct >= 70 ? "warn" : "ok";
    if (m_contextBar->property("level").toString() != QLatin1String(level)) {
        m_contextBar->setProperty("level", level);
        m_contextBar->style()->unpolish(m_contextBar);
        m_contextBar->style()->polish(m_contextBar);
    }
    m_contextLabel->setText(tr("Context %1%").arg(pct));

    int peak = pct;
    for (double v : m_contextSpark->values()) peak = qMax(peak, qRound(v));
    const QString tip = tr("Context window: %1 of %2 tokens used (%3%)\n"
                           "Peak this session: %4% — the line is Hermes's own usage over time")
                            .arg(shortCount(used), shortCount(size))
                            .arg(pct)
                            .arg(peak);
    m_contextLabel->setToolTip(tip);
    m_contextBar->setToolTip(tip);
    m_contextSpark->setToolTip(tip);
    const bool showExtras = !m_compactStatus;
    m_contextLabel->setVisible(showExtras);
    m_contextBar->setVisible(showExtras);
    m_contextSpark->setVisible(showExtras && !m_contextSpark->values().isEmpty());
}

void MainWindow::clearContextDisplay() {
    if (!m_contextLabel) return;
    m_contextLabel->clear();
    m_contextLabel->setToolTip(QString());
    m_contextBar->setValue(0);
    m_contextBar->setToolTip(QString());
    m_contextSpark->setValues({});
    m_contextSpark->setToolTip(QString());
    m_contextLabel->hide();
    m_contextBar->hide();
    m_contextSpark->hide();
}

void MainWindow::onContextUsage(int used, int size) {
    if (size <= 0) return;
    SessionMetrics::instance().noteContext(used, size);
    updateContextTrend();
    updateContextDisplay(used, size);
    syncActiveTab();
}

// Redraw the trend from what Hermes reported for this session. The series is
// percentages of the window, so two sessions stay comparable (fixed 0…100).
// The files panel shows the workspace of the host the session runs on: local
// paths locally, and an sshfs mount of the remote workspace for a remote host.
void MainWindow::openFilesPanel() {
    if (!m_files) return;
    m_files->refreshLocations();
    refreshFilesForWorkspace();
}

void MainWindow::refreshFilesForWorkspace() {
    if (!m_files) return;
    const HostProfile host = HostManager::active();
    if (!host.isLocal()) {
        const QString dest = host.destination.trimmed();
        if (dest.isEmpty()) {
            m_files->showMessage(tr("Settings → Connection: “%1” has no SSH destination.").arg(host.displayName()));
            return;
        }
        m_files->setRemoteWorkspaceHint(dest, cwd());
        m_files->openRemote(dest, QProcess::splitCommand(host.options), cwd());
        return;
    }
    m_files->setRemoteWorkspaceHint(QString(), QString());
    m_files->setRoot(cwd());
    m_files->refresh();
}

void MainWindow::updateContextTrend() {
    if (!m_contextSpark || !m_client) return;
    auto &metrics = SessionMetrics::instance();
    const QString id = m_client->sessionId();
    if (id.isEmpty()) return;
    const QList<double> series = metrics.contextPercentSeries(id);
    m_contextSpark->setValues(series);
    m_contextSpark->setVisible(!series.isEmpty());
    m_contextSpark->setFixedSize(theme().px(72), theme().px(16));
}

void MainWindow::onSessionTitle(const QString &title) {
    m_sessionTitle = title;
    if (auto *t = activeTab()) {
        t->title = title;
        if (t->client && !t->client->sessionId().isEmpty())
            m_sessionTitles.insert(t->client->sessionId(), title);
        updateTabChrome(t);
    }
    if (m_active) setActive(true);
    persistTabs();
}

void MainWindow::onCommandsUpdated() {
    QList<CommandCatalog::AdvertisedCommand> adv;
    for (const auto &c : m_client->slashCommands()) adv << CommandCatalog::AdvertisedCommand{c.name, c.description, c.hint};
    m_catalog.setAdvertised(adv);
}

void MainWindow::onTurnCompleted(const QString &stopReason, qint64 inputTokens, qint64 outputTokens) {
    endTurnUi();
    SessionMetrics::instance().endTurn(stopReason, inputTokens, outputTokens,
                                       QDateTime::currentMSecsSinceEpoch());
    const double secs = qMax<qint64>(1, QDateTime::currentMSecsSinceEpoch() - m_turnStartMs) / 1000.0;
    if (inputTokens > 0 || outputTokens > 0) {
        m_tokensLabel->setText(tr("↑ %1  ↓ %2 · %3 tok/s")
                                   .arg(shortCount(inputTokens), shortCount(outputTokens))
                                   .arg(outputTokens / secs, 0, 'f', 1));
        m_tokensLabel->setToolTip(tr("Last response: %1 input tokens, %2 output tokens in %3 s")
                                      .arg(inputTokens).arg(outputTokens).arg(secs, 0, 'f', 1));
    }
    if (stopReason == QLatin1String("cancelled")) m_chat->appendNotice(tr("Stopped"), ChatBlock::Warning);
    else if (stopReason == QLatin1String("max_tokens")) m_chat->appendNotice(tr("Response cut short: the model hit its output limit."), ChatBlock::Warning);
    else if (stopReason == QLatin1String("refusal")) m_chat->appendNotice(tr("The model declined to answer."), ChatBlock::Warning);
    // Hermes can end a failed turn "normally" after printing its own error text.
    if (stopReason != QLatin1String("cancelled")) diagnoseTurnFailure(QString());
    m_lastCommand.clear();
    m_turnError = false;
    m_turnErrorText.clear();
    updateUiState();
    if (!m_promptQueue.isEmpty()) {
        if (stopReason == QLatin1String("cancelled")) {
            // A stop means "hold on": keep the queue for the user to resume.
            showToast(tr("%n queued prompt(s) on hold — open Queue to send or clear them.", nullptr,
                         m_promptQueue.size()), 8000);
        } else {
            QTimer::singleShot(0, this, &MainWindow::pumpPromptQueue);
        }
    }
}

void MainWindow::onProcessExited(int code) {
    if (m_chat) m_chat->cancelRestoreReplay();
    if (m_busy) endTurnUi();
    m_opening = false;
    setActive(false);
    m_discoveryPages = 0;
    m_conn = Conn::Failed;
    m_connError = code == 0 ? tr("Hermes exited.") : tr("Hermes exited unexpectedly (code %1).").arg(code);
    rebuildConfigCombos();
    updateUiState();
}

void MainWindow::onTurnFailed(const QString &message) {
    endTurnUi();
    if (m_stallTimer) m_stallTimer->stop();
    m_lastCommand.clear();
    const QString shown = ui::maskSecrets(message);
    m_turnError = true;
    m_turnErrorText = shown;
    m_chat->appendNotice(shown, ChatBlock::Error);
    diagnoseTurnFailure(message);
    updateUiState();
}

namespace {
QString hermesErrorsLog() { return QDir(HermesConfig::hermesHome()).filePath(QStringLiteral("logs/errors.log")); }

// Lines Hermes logged to errors.log since `offset` (the whole tail when the
// file was rotated).
QString logSince(const QString &path, qint64 offset) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (offset < 0 || f.size() < offset) offset = qMax<qint64>(0, f.size() - 200000);
    f.seek(offset);
    return QString::fromUtf8(f.read(400000));
}

QString withThousands(const QString &n) {
    QString digits = n; digits.remove(QLatin1Char(','));
    return QLocale(QLocale::English).toString(digits.toLongLong());
}
} // namespace

// Hermes reports most turn failures as a bare "Internal error" and writes the
// real reason to its log. Read what it logged during this turn and say it.
void MainWindow::diagnoseTurnFailure(const QString &shown) {
    if (m_client->isRemote() || !HostManager::active().isLocal()) return;
    const QString logged = logSince(hermesErrorsLog(), m_turnLogOffset);
    static const QRegularExpression small(
        QStringLiteral("Model (\\S+) has a context window of ([\\d,]+) tokens, which is below the minimum ([\\d,]+)"));
    const auto m = small.match(logged);
    if (m.hasMatch()) {
        m_providerProblem = tr("The model %1 is served with a %2-token context window, and Hermes needs at least %3. "
                               "Nothing was sent to the model. Give the server more context (vLLM: --max-model-len 65536; "
                               "llama.cpp: -c 65536 with -np 1; Ollama: OLLAMA_CONTEXT_LENGTH=65536), then restart the "
                               "agent: Hermes remembers the old window until it restarts.")
                                .arg(m.captured(1), withThousands(m.captured(2)), withThousands(m.captured(3)));
        m_providerProblemAction = QStringLiteral("app:restart");
        m_chat->appendNotice(m_providerProblem, ChatBlock::Error);
        updateUiState();
        return;
    }
    static const QRegularExpression conn(QStringLiteral("APIConnectionError|APITimeoutError|Connection refused|"
                                                        "ConnectError|Connection error"));
    if (logged.contains(conn) || shown.contains(QLatin1String("respond in time"))
        || shown.contains(QLatin1String("Connection error"))) {
        checkEndpointDuringTurn();
    }
}

// Ask the configured model server whether it answers at all.
void MainWindow::checkEndpointDuringTurn() {
    if (m_client->isRemote() || !HostManager::active().isLocal()) return;
    const int seq = ++m_providerCheckSeq;
    QPointer<MainWindow> self(this);
    HermesConfig::read({QStringLiteral("model.base_url"), QStringLiteral("model.provider")}, this,
        [self, seq](const QList<HermesConfig::Change> &values, const QString &) {
            if (!self || seq != self->m_providerCheckSeq) return;
            QString base, provider;
            for (const auto &v : values) {
                if (v.key == QLatin1String("model.base_url") && v.wasSet) base = v.oldValue.trimmed();
                if (v.key == QLatin1String("model.provider") && v.wasSet) provider = v.oldValue.trimmed();
            }
            if (base.isEmpty() || base.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0) return;
            const QString url = LocalProvider::normalizeBaseUrl(base);
            if (url.isEmpty()) return;
            LocalProvider::probe(url, self, [self, seq, url, provider](const LocalProvider::ProbeResult &r) {
                if (!self || seq != self->m_providerCheckSeq) return;
                const bool unreachable = r.error == LocalProvider::ProbeError::Refused
                                         || r.error == LocalProvider::ProbeError::Timeout
                                         || r.error == LocalProvider::ProbeError::Network;
                if (unreachable) {
                    self->m_providerProblem = self->m_busy
                        ? tr("Can't reach the model server at %1 (%2). Hermes keeps retrying for several minutes; "
                             "you can press Stop. Start the server or fix the address in Connect a Model.")
                              .arg(url, r.message)
                        : tr("Can't reach the model server at %1 (%2). Start the server or fix the address, then "
                             "send the message again.").arg(url, r.message);
                    self->m_providerProblemAction = QStringLiteral("app:configure-provider");
                } else if (r.ok() && self->m_busy) {
                    return;   // reachable; Hermes is still working
                } else {
                    return;
                }
                Q_UNUSED(provider);
                if (!self->m_busy) self->m_chat->appendNotice(self->m_providerProblem, ChatBlock::Error);
                self->updateUiState();
            }, 6000);
        });
}

void MainWindow::onSessionFailed(const QString &message) {
    if (m_chat) m_chat->cancelRestoreReplay();
    if (auto tab = activeTabShared()) {
        if (tab->restoring) {
            handleRestoreFailure(tab);
            return;
        }
    }
    m_opening = false;
    setActive(false);
    if (m_waitingSessionForCommand) {
        m_waitingSessionForCommand = false;
        m_pendingQuietLines.clear();
        if (m_commandUi && m_commandUiWait == CommandUiWait::Apply) {
            m_commandUiWait = CommandUiWait::None;
            m_commandUi->endApply(false, tr("Couldn't apply that change right now."));
        }
    }
    if (!m_pendingPrompt.isEmpty() && m_chat->composerText().isEmpty()) m_chat->setComposerText(m_pendingPrompt);
    m_pendingPrompt.clear();
    m_chat->appendNotice(tr("Couldn't open the session: %1").arg(ui::maskSecrets(message)), ChatBlock::Error);
    updateUiState();
}

QString MainWindow::permKey(AcpClient *client, const QString &requestKey) const {
    return QString::number(reinterpret_cast<quintptr>(client), 16) + QLatin1Char('|') + requestKey;
}

void MainWindow::onPermissionRequested(const AcpClient::PermissionRequest &request) {
    if (auto tab = activeTabShared()) onTabPermissionRequested(tab, request);
}

void MainWindow::onTabPermissionRequested(const std::shared_ptr<Tab> &tab, const AcpClient::PermissionRequest &request) {
    if (!tab || !tab->alive || !tab->client) return;
    auto *dlg = new PermissionDialog(request, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    const QString key = request.key;
    const QString mapKey = permKey(tab->client, key);
    QPointer<AcpClient> owner(tab->client);
    tab->approvals++;
    updateTabChrome(tab.get());
    connect(dlg, &QDialog::finished, this, [this, dlg, key, mapKey, owner](int result) {
        m_permissionDialogs.remove(mapKey);
        const QString choice = dlg->choice();
        if (owner) {
            if (result != QDialog::Accepted || choice.isEmpty() || !owner->respondPermission(key, choice))
                owner->cancelPermission(key);
            if (auto t = findTabByClient(owner.data())) {
                t->approvals = qMax(0, t->approvals - 1);
                updateTabChrome(t.get());
            }
        }
        if (isActiveTab(activeTab())) updateUiState();
    });
    m_permissionDialogs.insert(mapKey, PermissionBinding{dlg, owner});
    if (isActiveTab(tab.get())) {
        m_stateDot->setState(QStringLiteral("warn"));
        m_stateLabel->setText(tr("Waiting for your approval…"));
    }
    QApplication::alert(this);
    dlg->open();
}

void MainWindow::cancelTabPermission(AcpClient *client, const QString &key) {
    const QString mapKey = permKey(client, key);
    if (m_permissionDialogs.contains(mapKey)) {
        const PermissionBinding binding = m_permissionDialogs.take(mapKey);
        if (binding.dialog) {
            binding.dialog->disconnect(this);
            binding.dialog->close();
        }
        if (auto t = findTabByClient(client)) {
            t->approvals = qMax(0, t->approvals - 1);
            updateTabChrome(t.get());
        }
    }
}

void MainWindow::onPermissionCancelled(const QString &key) {
    cancelTabPermission(m_client, key);
    updateUiState();
}

void MainWindow::onAgentRestarting(int attempt, int delayMs) {
    if (m_busy) endTurnUi();
    m_conn = Conn::Reconnecting;
    m_opening = false;
    setActive(false);
    m_connError = tr("Reconnecting (attempt %1, in %2 s)…").arg(attempt).arg(delayMs / 1000.0, 0, 'f', 1);
    updateUiState();
}

void MainWindow::onAgentRestartFailed(const QString &message) {
    if (m_busy) endTurnUi();
    m_conn = Conn::Failed;
    m_connError = message;
    updateUiState();
}

void MainWindow::onAgentVersionChanged(const QString &oldVersion, const QString &newVersion) {
    m_discoveredVersion.clear();   // re-read the command list for the new version
    m_chat->appendNotice(tr("Hermes updated %1 → %2 — refreshing commands").arg(oldVersion, newVersion), ChatBlock::Success);
    showToast(tr("Hermes updated %1 → %2").arg(oldVersion, newVersion), 5000);
    if (m_client->isReady()) startDiscovery(true);
}

void MainWindow::onSessionRestored(const QString &sessionId) {
    Q_UNUSED(sessionId);
    m_opening = false;
    // Auto-reconnect restored the session after an interrupted turn: clear the
    // previous turn's error so the status bar and tab dots agree (ready/green).
    m_turnError = false;
    m_turnErrorText.clear();
    if (auto *t = activeTab()) {
        t->error = false;
        t->errorMessage.clear();
    }
    setActive(true);
    SessionMetrics::instance().beginSession(m_client->sessionId());
    updateContextTrend();
    m_chat->finishRestoreReplay();
    m_chat->appendNotice(tr("Reconnected — session restored"), ChatBlock::Success);
    if (auto t = activeTabShared()) applyRememberedConfig(t);
    rebuildConfigCombos();
    // A resume response has no model catalogue; ask hermes status before
    // concluding anything about the provider.
    if (!m_client->isRemote()
        && (!m_client->configOptions().isEmpty() || !m_client->availableModels().isEmpty()))
        setNoProvider(false);
    checkProvider();
    startDiscovery(false);
    updateUiState();
    persistTabs();
}

// ─── App actions ──────────────────────────────────────────────────────────

void MainWindow::onPaletteAction(const QString &id) {
    m_slashPaletteFromComposer = false;
    if (m_palette) {
        const bool fromComposer = m_palette->lastActionFromComposer();
        m_palette->resetLastActionFromComposer();
        if (fromComposer && m_chat) {
            // The slash line lives in the composer now; the chosen command
            // consumes it, so clear it and return focus to the composer.
            m_chat->setComposerText(QString());
            m_chat->setCommandMenuActive(false);
            m_chat->focusComposer();
        }
    }
    if (id.startsWith(QLatin1String("run:"))) {
        const QString line = id.mid(4).trimmed();
        if (!line.isEmpty() && !openDialogForTypedCommand(line)) runCommand(line);
        return;
    }
    if (id.startsWith(QLatin1Char('/'))) { triggerCommand(id.mid(1)); return; }
    if (id == QLatin1String("app:new-session")) startNewSession();
    else if (id == QLatin1String("app:new-tab")) newTab();
    else if (id == QLatin1String("app:close-tab")) { if (m_activeTab >= 0) closeTab(m_activeTab); }
    else if (id == QLatin1String("app:next-tab")) {
        if (m_tabs.size() > 1) activateTab((m_activeTab + 1) % m_tabs.size());
    }
    else if (id == QLatin1String("app:prev-tab")) {
        if (m_tabs.size() > 1) activateTab((m_activeTab - 1 + m_tabs.size()) % m_tabs.size());
    }
    else if (id.startsWith(QLatin1String("app:tab-"))) {
        bool ok = false;
        const int n = id.mid(8).toInt(&ok);
        if (ok && n >= 1 && n <= m_tabs.size()) activateTab(n - 1);
    }
    else if (id == QLatin1String("app:end-session")) { if (m_client && m_client->isReady()) stopSession(); }
    else if (id == QLatin1String("app:stop")) { if (m_busy) m_client->cancelTurn(); }
    else if (id == QLatin1String("app:settings")) openSettings();
    else if (id == QLatin1String("app:agent-settings")) openSettings(QStringLiteral("agent"));
    else if (id == QLatin1String("app:quit")) close();
    else if (id == QLatin1String("app:workspace")) {
        openWorkspacePicker();
    }
    else if (id == QLatin1String("app:palette") || id == QLatin1String("app:all-commands")) openPalette();
    else if (id == QLatin1String("app:command-console")) {
        QScopedPointer<QDialog> d(CommandDialog::console(this));
        if (d->exec() == QDialog::Accepted) {
            if (auto *cd = qobject_cast<CommandDialog *>(d.data())) {
                const QString line = cd->commandLine();
                if (!openDialogForTypedCommand(line)) runCommand(line);
            }
        }
    }
    else if (id == QLatin1String("app:refresh-commands")) {
        if (!m_client->isReady()) { showToast(tr("Start a session to read the command list from Hermes.")); return; }
        startDiscovery(true);
        showToast(tr("Refreshing the command list from Hermes…"), 2500);
    }
    else if (id == QLatin1String("app:dismiss-provider-offer")) { m_offerProviderSetup = false; updateUiState(); }
    else if (id == QLatin1String("app:configure-provider")) {
        m_offerProviderSetup = false;
        if (!m_client->isRemote() && HostManager::active().isLocal()) {
            openProviderSetup();
        } else {
            openCloudProviderSetup();
        }
        updateUiState();
    }
    else if (id == QLatin1String("app:cloud-provider")) openCloudProviderSetup();
    else if (id == QLatin1String("app:config-backups")) {
        ConfigBackupsDialog dlg(this);
        connect(&dlg, &ConfigBackupsDialog::restored, this, [this]() { configRestored(); });
        dlg.exec();
    }
    else if (id == QLatin1String("app:dismiss-provider-problem")) {
        m_providerProblem.clear();
        m_turnError = false;
        m_turnErrorText.clear();
        updateUiState();
    }
    else if (id == QLatin1String("app:terminal-setup-done")) {
        m_awaitingTerminalSetup = false;
        onPaletteAction(QStringLiteral("app:restart"));
    }
    else if (id == QLatin1String("app:configuration")) openSettings(QStringLiteral("config"));
    else if (id == QLatin1String("app:check-updates")) {
        SettingsDialog *dlg = openSettings(QStringLiteral("agent"));
        if (dlg) dlg->checkForUpdates();
    }
    else if (id == QLatin1String("app:restart") || id == QLatin1String("app:retry")) {
        if (m_busy) endTurnUi();
        m_turnError = false;
        m_turnErrorText.clear();
        if (m_conn == Conn::Failed && !m_client->isConnected()) { connectToHermes(); return; }
        if (HostManager::active().isLocal() && !m_client->isRemote()) {
            // Restart Agent re-reads the saved executable override: a new
            // Settings path (or clearing it) applies now, not only on relaunch.
            const QString exe = currentLocalExecutable();
            m_launchExe = exe;
            for (const auto &tab : qAsConst(m_tabs))
                if (tab && tab->client && !tab->client->isRemote())
                    tab->client->setRequestedExecutable(exe);
        }
        m_conn = Conn::Reconnecting;
        m_connError = tr("Restarting Hermes…");
        updateUiState();
        m_client->restartAgent();
    }
    else if (id == QLatin1String("app:sidebar")) {
        const bool show = m_actions.value(id)->isChecked();
        m_rail->setVisible(show);
        m_railAutoHidden = false;
        QSettings().setValue(QStringLiteral("view/sidebar"), show);
    }
    else if (id == QLatin1String("app:files")) {
        const bool show = m_actions.value(id)->isChecked();
        m_files->setVisible(show);
        if (show) openFilesPanel();
        updateResponsive();
    }
    else if (id == QLatin1String("app:focus-composer")) m_chat->focusComposer();
    else if (id == QLatin1String("app:zoom-in")) applyZoom(0.1);
    else if (id == QLatin1String("app:zoom-out")) applyZoom(-0.1);
    else if (id == QLatin1String("app:zoom-reset")) applyZoom(0);
    else if (id == QLatin1String("app:theme-system")) theme().setMode(Theme::Mode::System);
    else if (id == QLatin1String("app:theme-light")) theme().setMode(Theme::Mode::Light);
    else if (id == QLatin1String("app:theme-dark")) theme().setMode(Theme::Mode::Dark);
    else if (id == QLatin1String("app:help")) openPalette();
    else if (id == QLatin1String("app:docs")) QDesktopServices::openUrl(QUrl(QString::fromLatin1(kDocsUrl)));
    else if (id == QLatin1String("app:install")) openHermesSetup();
    else if (id == QLatin1String("app:install-docs")) QDesktopServices::openUrl(QUrl(QString::fromLatin1(kInstallUrl)));
    else if (id == QLatin1String("app:shortcuts")) openSettings(QStringLiteral("shortcuts"));
    else if (id == QLatin1String("app:resume-last")) {
        for (QAction *a : m_recentMenu->actions()) {
            const QStringList d = a->data().toStringList();
            if (d.size() == 2) { resumeInNewTab(d[0], d[1]); return; }
        }
    }
    else if (id == QLatin1String("app:about")) {
        const QString agent = m_client->agentVersion().isEmpty()
            ? tr("not connected") : QStringLiteral("%1 %2").arg(m_client->agentName(), m_client->agentVersion());
        QMessageBox box(this);
        box.setWindowTitle(tr("About Consiglio"));
        box.setIconPixmap(QIcon(QStringLiteral(":/logo.svg")).pixmap(theme().px(56), theme().px(56)));
        box.setTextFormat(Qt::RichText);
        box.setText(tr("<h3 style='margin:0'>Consiglio · Hermes</h3><p>Version %1</p>"
                       "<p>A native desktop client for the Hermes Agent, over the Agent Client Protocol.</p>"
                       "<p>Hermes: %2<br>%3 commands available</p>")
                        .arg(QApplication::applicationVersion(), agent.toHtmlEscaped())
                        .arg(m_catalog.count()));
        box.exec();
    }
}

// ─── Model provider ───────────────────────────────────────────────────────

void MainWindow::checkProvider() {
    if (m_client->isRemote() || !HostManager::active().isLocal()) {
        setNoProvider(false);
        return;
    }
    QPointer<MainWindow> self(this);
    HermesCli::run({QStringLiteral("status")}, this, [self](int code, const QString &out) {
        if (!self || code != 0) return;
        static const QRegularExpression none(QStringLiteral("Providers:\\s*none connected"));
        const bool missing = out.contains(none);
        self->setNoProvider(missing);
    }, 30000);
}

void MainWindow::checkProviderForTab(const std::shared_ptr<Tab> &tab) {
    if (!tab || !tab->alive || !tab->client) return;
    if (tab->client->isRemote() || !HostManager::active().isLocal()) {
        if (tab->noProvider) {
            tab->noProvider = false;
            if (isActiveTab(tab.get())) { m_noProvider = false; updateUiState(); }
            else updateTabChrome(tab.get());
        }
        return;
    }
    QPointer<MainWindow> self(this);
    HermesCli::run({QStringLiteral("status")}, this, [self, tab](int code, const QString &out) {
        if (!self || code != 0 || !tab || !tab->alive || !tab->client) return;
        static const QRegularExpression none(QStringLiteral("Providers:\\s*none connected"));
        const bool missing = out.contains(none);
        if (tab->noProvider == missing) return;
        tab->noProvider = missing;
        if (self->isActiveTab(tab.get())) {
            self->m_noProvider = missing;
            self->rebuildConfigCombos();
            self->updateUiState();
        } else {
            self->updateTabChrome(tab.get());
        }
    }, 30000);
}

LocalProviderDialog *MainWindow::openProviderSetup() {
    if (m_providerDialog) {
        m_providerDialog->raise();
        m_providerDialog->activateWindow();
        return m_providerDialog;
    }
    auto *dlg = new LocalProviderDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowModality(Qt::WindowModal);
    connect(dlg, &LocalProviderDialog::applied, this, &MainWindow::providerApplied);
    connect(dlg, &LocalProviderDialog::restored, this, &MainWindow::configRestored);
    connect(dlg, &LocalProviderDialog::cloudSetupRequested, this, [this]() {
        QTimer::singleShot(0, this, &MainWindow::openCloudProviderSetup);
    });
    connect(dlg, &LocalProviderDialog::setupRequested, this, [this]() {
        QTimer::singleShot(0, this, [this]() { openHermesSetup(); });
    });
    m_providerDialog = dlg;
    dlg->show();
    return dlg;
}

void MainWindow::openCloudProviderSetup() {
    QList<QStringList> advertised;
    for (const auto &m : m_client->authMethods())
        if (m.type == QLatin1String("terminal") && !m.args.isEmpty()) advertised << m.args;
    const QStringList args = HermesCli::providerSetupArgs(advertised);
    const QString command = QStringLiteral("hermes ") + args.join(QLatin1Char(' '));
    if (m_client->isRemote() || !HostManager::active().isLocal()) {
        QMessageBox::information(this, tr("Configure Provider"),
            tr("Hermes runs on %1. Run this there, then restart the agent:\n\n    %2")
                .arg(HostManager::active().displayName(), command));
        return;
    }
    QString backup, error;
    if (!HermesConfig::prepareExternalEdit(this, command, &backup, &error)) {
        if (!error.isEmpty()) QMessageBox::warning(this, tr("Configure Provider"), error);
        return;
    }
    const QString statusFile = HermesCli::openInTerminalTracked(args, &error);
    if (!error.isEmpty()) {
        QMessageBox::information(this, tr("Configure Provider"),
            tr("Couldn't open a terminal (%1).\n\nRun this yourself, then restart the agent:\n\n    %2")
                .arg(error, command));
        return;
    }
    m_awaitingTerminalSetup = true;
    watchTerminalSetup(statusFile);
    updateUiState();
}

// Watch how the wizard in the terminal ended, so a failure (an unknown
// option, a crash) is reported instead of looking like success.
void MainWindow::watchTerminalSetup(const QString &statusFile) {
    m_terminalSetupStatus = statusFile;
    if (statusFile.isEmpty()) return;
    if (!m_terminalSetupPoll) {
        m_terminalSetupPoll = new QTimer(this);
        m_terminalSetupPoll->setInterval(1000);
        connect(m_terminalSetupPoll, &QTimer::timeout, this, &MainWindow::checkTerminalSetup);
    }
    m_terminalSetupPoll->start();
}

void MainWindow::checkTerminalSetup() {
    if (m_terminalSetupStatus.isEmpty() || !m_awaitingTerminalSetup) {
        if (m_terminalSetupPoll) m_terminalSetupPoll->stop();
        return;
    }
    QFile f(m_terminalSetupStatus);
    if (!f.open(QIODevice::ReadOnly)) return;
    bool ok = false;
    const int code = QString::fromUtf8(f.readAll()).trimmed().toInt(&ok);
    if (!ok) return;
    m_terminalSetupPoll->stop();
    QFile::remove(m_terminalSetupStatus);
    m_terminalSetupStatus.clear();
    if (code == 0) return;
    m_awaitingTerminalSetup = false;
    showToast(code == 129
                  ? tr("The terminal running Hermes's provider setup was closed before it finished. "
                       "Check Settings › Connect a Local Model, or run it again.")
                  : tr("Hermes's provider setup stopped with an error (exit code %1), so nothing may have been "
                       "configured. The terminal shows why.").arg(code), 10000);
    checkProvider();
    updateUiState();
}

void MainWindow::setNoProvider(bool none) {
    if (none == m_noProvider) return;
    m_noProvider = none;
    rebuildConfigCombos();   // no model picker for a model that can't be used
    updateUiState();
}

void MainWindow::providerApplied(const QString &model, const QString &baseUrl) {
    // Legacy dialog signal: funnel it through the same one-consequence path.
    // When the change already came through ProviderState::applyHermesDefault,
    // noteGlobalApplied dedupes the identical ref within this action.
    ModelRef ref = ProviderState::instance().fromConfig(QString(), baseUrl, model);
    ref.scope = QStringLiteral("hermes-default");
    ProviderState::instance().noteGlobalApplied(ref, QStringLiteral("dialog-applied"));
}

void MainWindow::configRestored() {
    checkProvider();
    ProviderState::instance().reloadConfigCatalog();
    ProviderState::instance().reloadAndNotifyApplied(QStringLiteral("config-restore"), this);
}

void MainWindow::onGlobalDefaultApplied(const QString &source) {
    setNoProvider(false);
    m_offerProviderSetup = false;
    const ModelRef g = ProviderState::instance().globalDefault();
    const QString display = g.valid ? g.label() : ProviderState::instance().globalDisplayLine();
    if (m_conn == Conn::Connected && !m_busy) {
        startSession(cwd());   // a new session reads the new config; the model list refreshes
        if (source == QLatin1String("config-restore"))
            showToast(tr("Restored Hermes's config — started a new session with it."), 6000);
        else
            showToast(tr("Hermes default for new sessions: %1 — started a new session.").arg(display), 6000);
    } else if (m_busy || (m_client && m_client->isBusy())) {
        showToast(tr("Hermes default for new sessions set — it applies to the next session. Current session stays "
                     "on its model until its turn finishes."), 8000);
    } else {
        if (source == QLatin1String("config-restore"))
            showToast(tr("Restored Hermes's config — new sessions use it."), 6000);
        else
            showToast(tr("Hermes default for new sessions: %1 — new sessions use it.").arg(display), 6000);
    }
    updateUiState();
    updateModelLabel();
}

// ─── UI state ─────────────────────────────────────────────────────────────

QString MainWindow::stateText() const { return m_stateLabel ? m_stateLabel->fullText() : QString(); }

void MainWindow::updateUiState() {
    if (!m_chat || !m_client) return;
    const bool connected = m_conn == Conn::Connected;
    const bool session = m_client->isReady();
    QString dot, label;
    switch (m_conn) {
    case Conn::Connecting: dot = "busy"; label = tr("Connecting to Hermes…"); break;
    case Conn::Reconnecting: dot = "warn"; label = m_connError.isEmpty() ? tr("Reconnecting…") : m_connError; break;
    case Conn::Failed: dot = "error"; label = tr("Not connected"); break;
    case Conn::Connected:
        if (m_opening) { dot = "busy"; label = tr("Opening session…"); }
        else if (m_busy) { dot = "busy"; label = m_lastCommand.isEmpty() ? tr("Hermes is working…") : tr("Running %1…").arg(m_lastCommand.section(' ', 0, 0)); }
        else if (session && m_turnError) {
            dot = "error";
            label = m_turnErrorText.isEmpty()
                ? tr("Error") : tr("Error · %1").arg(m_turnErrorText.simplified().left(120));
        }
        else if (session && m_noProvider) { dot = "warn"; label = tr("Ready · no model"); }
        else if (session) { dot = "ok"; label = tr("Ready"); }
        else { dot = "ok"; label = tr("Connected"); }
        break;
    }
    if (connected && !m_client->agentVersion().isEmpty() && !m_busy && !m_opening)
        label += QStringLiteral(" · Hermes %1").arg(m_client->agentVersion());
    if (connected && m_client->isRemote() && !m_busy && !m_opening)
        label += QStringLiteral(" · %1").arg(HostManager::active().displayName());
    m_stateDot->setState(dot);
    m_stateLabel->setFullText(label);
    if (m_rail) m_rail->setActiveDotState(dot);

    // Not installed is a setup step, not a crash: say so and offer the
    // installer. Only for the local host and automatic resolution (a pinned
    // override that doesn't resolve is a path error, not a missing install).
    const bool pinnedOverride = !m_executable.isEmpty() || !HermesSetup::launchExecutable().isEmpty();
    m_hermesMissing = m_conn == Conn::Failed && !pinnedOverride && HostManager::active().isLocal()
                      && !HermesSetup::executableResolves(HermesSetup::Environment::current());
    if (m_conn == Conn::Failed && m_hermesMissing) {
        m_chat->showBanner(QStringLiteral("warning"), tr("Hermes isn't installed"),
                           tr("Consiglio needs Hermes Agent on this computer. Install it from here: the official "
                              "installer takes a few minutes, and nothing is installed until you confirm."),
                           {{QStringLiteral("app:install"), tr("Install Hermes…"), true},
                            {QStringLiteral("app:agent-settings"), tr("Settings…"), false}});
    } else if (m_conn == Conn::Failed) {
        m_chat->showBanner(QStringLiteral("error"), tr("Hermes isn't running"),
                           m_connError.isEmpty() ? tr("Consiglio couldn't connect to the Hermes agent.") : ui::maskSecrets(m_connError),
                           {{QStringLiteral("app:retry"), tr("Retry"), true}, {QStringLiteral("app:agent-settings"), tr("Settings…"), false}});
    } else if (m_conn == Conn::Connected && m_awaitingTerminalSetup) {
        m_chat->showBanner(QStringLiteral("info"), tr("Finish provider setup in the terminal"),
                           tr("When Hermes's setup is done, reconnect so new sessions use the provider you chose."),
                           {{QStringLiteral("app:terminal-setup-done"), tr("Done — Reconnect"), true},
                            {QStringLiteral("app:config-backups"), tr("Undo…"), false}});
    } else if (m_conn == Conn::Connected && m_offerProviderSetup && !m_client->isRemote()) {
        m_chat->showBanner(QStringLiteral("info"), tr("Hermes is installed"),
                           tr("Next, give it a model to talk to: a cloud provider or a model running on this computer."),
                           {{QStringLiteral("app:configure-provider"), tr("Configure Provider…"), true},
                            {QStringLiteral("app:dismiss-provider-offer"), tr("Later"), false}});
    } else if (m_conn == Conn::Connected && m_noProvider && !m_client->isRemote()) {
        m_chat->showBanner(QStringLiteral("warning"), tr("Hermes has no model yet"),
                           tr("Hermes is running, but it isn't connected to an AI provider, so it can't answer. "
                              "Connect a model running on this computer or your network (no key needed), or set up a cloud provider."),
                           {{QStringLiteral("app:configure-provider"), tr("Connect a Model…"), true},
                            {QStringLiteral("app:cloud-provider"), tr("Cloud Provider…"), false}});
    } else if (m_conn == Conn::Connected && !m_providerProblem.isEmpty()) {
        const bool restart = m_providerProblemAction == QLatin1String("app:restart");
        m_chat->showBanner(QStringLiteral("error"), tr("The model server isn't usable yet"), m_providerProblem,
                           {{m_providerProblemAction, restart ? tr("Restart Agent") : tr("Connect a Model…"), true},
                            {QStringLiteral("app:dismiss-provider-problem"), tr("Dismiss"), false}});
    } else if (m_conn == Conn::Reconnecting) {
        m_chat->showBanner(QStringLiteral("warning"), tr("Reconnecting to Hermes"),
                           tr("Hermes restarted (an update, or it exited). Your session will be reopened automatically."));
    } else {
        m_chat->hideBanner();
    }

    if (!connected) m_chat->setComposerEnabled(false, m_conn == Conn::Failed ? tr("Hermes isn't connected") : tr("Connecting to Hermes…"));
    else if (m_opening) m_chat->setComposerEnabled(false, tr("Opening session…"));
    else m_chat->setComposerEnabled(true, session ? tr("Message Hermes…   / for commands") : tr("Message Hermes to start a session…   / for commands"));

    m_rail->setConnected(connected);
    updateEmptyState();
    updateActionStates();
    syncActiveTab();
}

void MainWindow::updateEmptyState() {
    if (!m_chat) return;
    using QA = ChatPane::QuickAction;
    const auto sc = [this](const char *id) {
        QAction *a = m_actions.value(QString::fromLatin1(id));
        return a ? a->shortcut().toString(QKeySequence::NativeText) : QString();
    };
    switch (m_conn) {
    case Conn::Connecting:
        m_chat->setEmptyState(tr("Connecting to Hermes…"), tr("Starting the agent. This usually takes a few seconds."), {}, true);
        return;
    case Conn::Reconnecting:
        m_chat->setEmptyState(tr("Reconnecting…"), tr("Hermes restarted. Your session will be reopened automatically."), {}, true);
        return;
    case Conn::Failed:
        if (m_hermesMissing) {
            m_chat->setEmptyState(tr("Hermes isn't installed"),
                                  tr("Consiglio is a desktop client for Hermes Agent. Install Hermes to get started, "
                                     "or point Consiglio at a hermes you already have."),
                                  {QA{"app:install", tr("Install Hermes"), tr("Run the official installer from here"), "download", QString()},
                                   QA{"app:agent-settings", tr("Hermes Settings"), tr("Use a different hermes executable"), "settings", sc("app:settings")},
                                   QA{"app:retry", tr("Try Again"), tr("Look for Hermes again"), "refresh-cw", sc("app:restart")},
                                   QA{"app:install-docs", tr("Install Guide"), tr("Hermes's install docs in your browser"), "book-open", QString()}});
            return;
        }
        m_chat->setEmptyState(tr("Hermes isn't running"),
                              tr("Check that Hermes is installed and on your PATH, or point Consiglio at it in Settings."),
                              {QA{"app:retry", tr("Try Again"), tr("Reconnect to Hermes"), "refresh-cw", sc("app:restart")},
                               QA{"app:agent-settings", tr("Hermes Settings"), tr("Executable, setup and diagnostics"), "settings", sc("app:settings")},
                               QA{"app:install", tr("Set Up Hermes"), tr("Install, or choose another hermes"), "download", QString()},
                               QA{"app:docs", tr("Documentation"), tr("Hermes docs in your browser"), "book-open", QString()}});
        return;
    case Conn::Connected:
        break;
    }
    if (m_opening) {
        m_chat->setEmptyState(tr("Opening session…"), QDir::toNativeSeparators(cwd()), {}, true);
        return;
    }
    if (!m_client->isReady()) {
        bool hasRecent = false;
        for (QAction *a : m_recentMenu->actions()) if (a->data().toStringList().size() == 2) { hasRecent = true; break; }
        QList<QA> actions{QA{"app:new-session", tr("New Session"), tr("Start fresh in %1").arg(QDir(cwd()).dirName().isEmpty() ? cwd() : QDir(cwd()).dirName()), "message-square-plus", sc("app:new-session")},
                          QA{"app:workspace", tr("Choose Folder"), tr("Pick where Hermes works"), "folder-open", sc("app:workspace")}};
        if (hasRecent) actions << QA{"app:resume-last", tr("Resume Last"), tr("Pick up where you left off"), "history", QString()};
        else actions << QA{"app:settings", tr("Settings"), tr("Theme, model and Hermes setup"), "settings", sc("app:settings")};
        actions << QA{"app:palette", tr("Browse Commands"), tr("Every Hermes command"), "command", sc("app:palette")};
        m_chat->setEmptyState(tr("What should Hermes work on?"),
                              tr("Type a message to start a session in %1, or pick an action.").arg(QDir::toNativeSeparators(cwd())),
                              actions);
        return;
    }
    QList<QA> actions;
    if (m_catalog.contains(QStringLiteral("status")))
        actions << QA{"/status", tr("Session Status"), tr("Model, tokens and settings"), "activity", QString()};
    if (m_catalog.contains(QStringLiteral("tools")))
        actions << QA{"/tools", tr("Tools"), tr("What Hermes can use"), "wrench", QString()};
    if (m_catalog.contains(QStringLiteral("help")))
        actions << QA{"/help", tr("Hermes Help"), tr("How Hermes commands work"), "circle-help", QString()};
    else
        actions << QA{"app:settings", tr("Settings"), tr("Theme, model and Hermes setup"), "settings", sc("app:settings")};
    actions << QA{"app:palette", tr("All Commands"), m_catalog.count() == 1 ? tr("1 command available") : tr("%1 commands available").arg(m_catalog.count()), "command", sc("app:palette")};
    m_chat->setEmptyState(tr("Hermes is ready"), tr("Ask anything, or run one of Hermes's commands."), actions);
}

void MainWindow::updateModelLabel() {
    if (!m_modelLabel || !m_client) return;
    if (m_noProvider && m_client->isReady()) {
        m_modelLabel->setFullText(tr("No model"));
        m_modelLabel->setToolTip(tr("Model for this session (this tab): none — Hermes isn't connected to an AI "
                                    "provider yet. Configure Provider… gives it a Hermes default for new sessions."));
        ui::describe(m_modelLabel, tr("Model for this session (this tab): none"),
                     tr("This tab has no session model; Hermes has no Hermes default for new sessions configured"));
        m_modelLabel->setVisible(true);
        return;
    }
    ModelRef ref = ProviderState::instance().sessionModel(m_client);
    if (!ref.valid) {
        for (const auto &o : m_client->configOptions()) {
            if (o.category != QLatin1String("model") && o.id != QLatin1String("model")) continue;
            ref = ProviderState::instance().parseChoice(o.currentValue);
            ref.scope = QStringLiteral("session");
            break;
        }
    }
    if (!ref.valid) {
        m_modelLabel->setFullText(QString());
        m_modelLabel->setToolTip(QString());
        ui::describe(m_modelLabel, tr("Model for this session (this tab): none"));
        m_modelLabel->setVisible(false);
        return;
    }
    const QString txt = tr("Session: %1").arg(ref.label());
    const ModelRef g = ProviderState::instance().globalDefault();
    QString tip = tr("Model for this session (this tab) · this session only · Hermes default: %1")
                      .arg(g.valid ? g.label() : ProviderState::instance().globalDisplayLine());
    const QString detail = ref.tooltip();
    if (!detail.isEmpty()) tip += QLatin1Char('\n') + detail;
    tip += QLatin1Char('\n') + tr("Scope: Model for this session (this tab) — this tab's next turn only; the Hermes "
                                  "default for new sessions is separate.");
    m_modelLabel->setFullText(txt);
    ui::describe(m_modelLabel, tr("Model for this session (this tab): %1").arg(ref.label()), tip);
    m_modelLabel->setVisible(true);
}

void MainWindow::updateActionStates() {
    if (m_actions.isEmpty()) return;
    const bool connected = m_conn == Conn::Connected;
    const bool session = m_client->isReady();
    auto en = [this](const char *id, bool on) { if (QAction *a = m_actions.value(QString::fromLatin1(id))) a->setEnabled(on); };
    en("app:new-session", connected && !m_opening);
    en("app:end-session", session && !m_opening);
    en("app:stop", m_busy);
    en("app:refresh-commands", session && !m_busy);
    en("app:help", connected);
    en("app:command-console", connected);
    en("app:configure-provider", true);
    const auto setTree = [connected](QMenu *menu, auto &&self) -> void {
        for (QAction *a : menu->actions()) {
            if (a->property("catalogCommand").isValid() || a->property("catalogGroup").isValid()) a->setEnabled(connected);
            if (a->menu() && a->property("catalogGroup").isValid()) self(a->menu(), self);
        }
    };
    if (m_hermesMenu) setTree(m_hermesMenu, setTree);
    if (m_sessionMenu) setTree(m_sessionMenu, setTree);
}

void MainWindow::beginTurnUi() {
    m_busy = true;
    m_turnError = false;
    m_turnErrorText.clear();
    m_streamedChars = 0;
    m_turnStartMs = QDateTime::currentMSecsSinceEpoch();
    SessionMetrics::instance().beginTurn(m_turnStartMs);
    m_timerLabel->setText(QStringLiteral("0:00"));
    m_tokensLabel->clear();
    m_turnTimer->start();
    m_chat->setBusy(true, m_lastCommand.isEmpty() ? tr("Thinking") : tr("Running %1").arg(m_lastCommand.section(' ', 0, 0)));
    m_turnLogOffset = QFileInfo(hermesErrorsLog()).exists() ? QFileInfo(hermesErrorsLog()).size() : 0;
    ++m_providerCheckSeq;
    if (!m_providerProblem.isEmpty()) m_providerProblem.clear();
    if (!m_stallTimer) {
        m_stallTimer = new QTimer(this);
        m_stallTimer->setSingleShot(true);
        m_stallTimer->setInterval(20000);
        connect(m_stallTimer, &QTimer::timeout, this, [this]() {
            // Nothing from the model yet: see whether its server answers.
            if (m_busy && m_streamedChars == 0) checkEndpointDuringTurn();
        });
    }
    m_stallTimer->start();
    updateUiState();
}

void MainWindow::endTurnUi() {
    if (m_stallTimer) m_stallTimer->stop();
    m_chat->finalizeTurn();
    m_chat->setBusy(false);
    m_busy = false;
    m_turnTimer->stop();
    onTimerTick();
}

void MainWindow::onTimerTick() {
    if (!m_turnStartMs) return;
    const qint64 elapsed = (QDateTime::currentMSecsSinceEpoch() - m_turnStartMs) / 1000;
    m_timerLabel->setText(QStringLiteral("%1:%2").arg(elapsed / 60).arg(elapsed % 60, 2, 10, QLatin1Char('0')));
    if (m_busy && elapsed >= 1 && m_streamedChars > 0) {
        const double est = m_streamedChars / 4.0;
        m_tokensLabel->setText(tr("↓ ~%1 · ~%2 tok/s").arg(shortCount(qint64(est))).arg(est / elapsed, 0, 'f', 1));
    }
}

void MainWindow::showToast(const QString &text, int ms) { statusBar()->showMessage(text, ms); }

void MainWindow::applyZoom(double delta) {
    theme().setScale(delta == 0 ? 1.0 : theme().scale() + delta);
}

void MainWindow::restyle() {
    Theme &t = theme();
    const auto reicon = [&t](QObject *o) {
        const QString name = o->property("themeIcon").toString();
        if (name.isEmpty()) return;
        if (auto *a = qobject_cast<QAction *>(o)) a->setIcon(t.icon(name));
        else if (auto *m = qobject_cast<QMenu *>(o)) m->setIcon(t.icon(name));
    };
    for (QAction *a : findChildren<QAction *>()) reicon(a);
    for (QMenu *m : findChildren<QMenu *>()) {
        reicon(m);
        for (QAction *a : m->actions()) reicon(a);
    }
    m_rail->setFixedWidth(t.px(268));
    m_toolbar->setIconSize(QSize(t.px(16), t.px(16)));
    m_contextBar->setFixedWidth(t.px(72));
    if (m_contextSpark) {
        m_contextSpark->setFixedSize(t.px(72), t.px(16));
        m_contextSpark->restyle();
    }
    for (const char *id : {"app:theme-system", "app:theme-light", "app:theme-dark"}) {
        const Theme::Mode mode = Theme::modeFromName(QString::fromLatin1(id).mid(10));
        if (QAction *a = m_actions.value(QString::fromLatin1(id))) a->setChecked(t.mode() == mode);
    }
    rebuildConfigCombos();
    for (const auto &tab : qAsConst(m_tabs)) {
        if (tab && tab->button) {
            if (auto *closeBtn = tab->button->findChild<QToolButton *>(QStringLiteral("tabClose")))
                closeBtn->setIcon(t.icon(QStringLiteral("x")));
        }
    }
    if (m_newTabBtn) m_newTabBtn->setIcon(t.icon(QStringLiteral("plus")));
    updateAllTabChromes();
}

QList<QPair<QString, QString>> MainWindow::shortcutList() const {
    QList<QPair<QString, QString>> list;
    const char *order[] = {"app:new-session", "app:new-tab", "app:close-tab", "app:next-tab", "app:prev-tab", "app:stop", "app:end-session",
                           "app:palette", "app:workspace", "app:sidebar", "app:files", "app:focus-composer", "app:settings",
                           "app:restart", "app:zoom-in", "app:zoom-out", "app:zoom-reset", "app:help",
                           "app:shortcuts", "app:quit"};
    for (const char *id : order) {
        QAction *a = m_actions.value(QString::fromLatin1(id));
        if (!a || a->shortcut().isEmpty()) continue;
        QString text = a->text().remove(QLatin1Char('&'));
        if (text.endsWith(QStringLiteral("…"))) text.chop(1);
        list << qMakePair(text, a->shortcut().toString(QKeySequence::NativeText));
    }
    list << qMakePair(tr("Command Palette (alternate)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P).toString(QKeySequence::NativeText));
    list << qMakePair(tr("Send message"), tr("Enter"));
    list << qMakePair(tr("New line"), tr("Shift+Enter"));
    list << qMakePair(tr("Stop response (while answering)"), tr("Esc"));
    list << qMakePair(tr("Previous / next sent message"), tr("Up / Down"));
    list << qMakePair(tr("Commands (in an empty message box)"), QStringLiteral("/"));
    return list;
}

void MainWindow::showEvent(QShowEvent *event) {
    QMainWindow::showEvent(event);
    revealActiveTab();
}

void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    updateResponsive();
    revealActiveTab();
}

void MainWindow::updateResponsive() {
    if (!m_rail || !m_toolbar) return;
    Theme &t = theme();
    const int w = width();
    // The sidebar steps aside when the window gets narrow (the user's choice is restored
    // when the window widens again; Ctrl+B still toggles it).
    const bool wantRail = m_actions.value("app:sidebar") && m_actions.value("app:sidebar")->isChecked();
    // Decide from the room the centre column will actually have, not from the
    // window width alone: the Files panel takes space too, and the rail sizes
    // scale with the base font and UI zoom. At the documented 720×480 minimum
    // with the default 12 px base font, opening Files leaves ~460 px beside the
    // rail, which is too tight for both, so the rail steps aside (as it already
    // did at 13 px).
    const bool filesOpen = m_files && m_files->isVisible();
    const int filesW = filesOpen ? qMax(t.px(280), m_files->width()) : 0;
    const int withoutRail = w - filesW;
    const bool narrow = w < t.px(760) || withoutRail < t.px(760);
    if (wantRail) {
        m_railAutoHidden = narrow;
        m_rail->setVisible(!narrow);
    }
    // At narrow widths keep the status bar readable: elide the model label
    // more aggressively and step aside the lower-priority timing/context
    // widgets rather than clipping text mid-character.
    m_compactStatus = w < t.px(900);
    if (m_modelLabel) m_modelLabel->setMaximumWidth(t.px(m_compactStatus ? 170 : 320));
    if (m_timerLabel) m_timerLabel->setVisible(!m_compactStatus);
    if (m_tokensLabel) m_tokensLabel->setVisible(!m_compactStatus);
    if (m_compactStatus) {
        if (m_contextLabel) m_contextLabel->hide();
        if (m_contextBar) m_contextBar->hide();
        if (m_contextSpark) m_contextSpark->hide();
    }
    // When the toolbar runs out of room, secondary pickers (reasoning, mode,
    // …) step out first, then the Commands label, then the model picker.
    // They all stay reachable in Settings → Session and the Hermes menu.
    auto *paletteBtn = qobject_cast<QToolButton *>(m_toolbar->widgetForAction(m_actions.value("app:palette")));
    if (paletteBtn) paletteBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    QList<QAction *> secondary, primary;
    for (QAction *a : qAsConst(m_configActions)) {
        a->setVisible(true);
        auto *combo = qobject_cast<QComboBox *>(m_toolbar->widgetForAction(a));
        if (!combo) continue;
        (combo->property("themeIcon").toString() == QLatin1String("cpu") ? primary : secondary) << a;
    }
    const int spacing = m_toolbar->layout() ? m_toolbar->layout()->spacing() : 4;
    auto needed = [&]() {
        int total = m_toolbar->contentsMargins().left() + m_toolbar->contentsMargins().right() + t.px(24);
        for (QAction *a : m_toolbar->actions()) {
            if (!a->isVisible() || a == m_configAnchor) continue;
            QWidget *wid = m_toolbar->widgetForAction(a);
            total += (wid ? wid->sizeHint().width() : t.px(12)) + spacing;
        }
        return total;
    };
    const int avail = m_toolbar->width() > 0 ? m_toolbar->width() : w;
    while (needed() > avail && !secondary.isEmpty()) secondary.takeLast()->setVisible(false);
    if (needed() > avail && paletteBtn) paletteBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
    while (needed() > avail && !primary.isEmpty()) primary.takeLast()->setVisible(false);
    bool anyCombo = false;
    for (QAction *a : qAsConst(m_configActions))
        if (qobject_cast<QComboBox *>(m_toolbar->widgetForAction(a)) && a->isVisible()) anyCombo = true;
    for (QAction *a : qAsConst(m_configActions))
        if (a->isSeparator()) a->setVisible(anyCombo);
}

void MainWindow::closeEvent(QCloseEvent *event) {
    if (!m_suppressPersist) persistTabs();
    // Lazy cleanup: unmount owned sshfs mounts on app exit.
    if (m_files) m_files->releaseRemote();
    RemoteMount::cleanupOwned();
    for (const auto &tab : qAsConst(m_tabs))
        if (tab && tab->client) tab->client->shutdown();
    event->accept();
}

// ─── Unified workspace picker (affinity rule + sshfs anchor) ──────────────

WorkspacePicker *MainWindow::createWorkspacePicker(QWidget *parent) {
    const HostProfile host = HostManager::active();
    QString start = QSettings().value(QStringLiteral("workspace/last/%1").arg(host.id)).toString();
    if (start.isEmpty()) start = cwd();
    return new WorkspacePicker(host, start, parent ? parent : this);
}

void MainWindow::applyWorkspace(const QString &dir, const HostProfile &host) {
    if (dir.trimmed().isEmpty()) return;
    m_cwd = QDir::cleanPath(dir);
    if (m_chat) m_chat->setMediaBaseDir(m_cwd);
    if (m_rail) {
        m_rail->setWorkspace(m_cwd);
        m_rail->setHost(host.displayName(), !host.isLocal());
    }
    QSettings settings;
    settings.setValue(QStringLiteral("session/workspace"), m_cwd);
    settings.setValue(QStringLiteral("workspace/last/%1").arg(host.id), m_cwd);
    if (m_files && m_files->isVisible()) refreshFilesForWorkspace();
    refreshSessionList();
    updateEmptyState();
}

void MainWindow::openWorkspacePicker() {
    QScopedPointer<WorkspacePicker> dlg(createWorkspacePicker(this));
    if (dlg->exec() != QDialog::Accepted) return;
    const WorkspacePicker::Result r = dlg->result();
    if (!r.accepted) return;
    if (r.switchToLocal) {
        if (!HostManager::setActiveId(QLatin1String(HostManager::localId()))) {
            showToast(tr("Couldn't switch the Hermes connection (config backup blocked)."), 6000);
            return;
        }
        const HostProfile local = HostManager::active();
        applyWorkspace(r.workspacePath, local);
        connectToHermes();   // switching host is a reconnect
        showToast(tr("Switched Hermes connection to This machine."), 5000);
        return;
    }
    applyWorkspace(r.workspacePath, HostManager::active());
}

// ─── File picker ──────────────────────────────────────────────────────────

void MainWindow::onFilePathRequested(int column, bool relative) {
    m_filePickerColumn = column;
    m_filePickerRelative = relative;
    const HostProfile host = HostManager::active();
    if (!host.isLocal()) {
        // Remote-aware: browse the REMOTE workspace over sshfs and insert
        // remote paths (relative to the remote cwd for "./"). Never silently
        // scan the local disk for a remote session.
        const QString dest = host.destination.trimmed();
        const QString remoteRoot = cwd();
        if (dest.isEmpty()) {
            m_filePicker->showUnavailable(remoteRoot,
                                          tr("Settings → Connection: “%1” has no SSH destination.")
                                              .arg(host.displayName()));
            return;
        }
        const MountResult m = RemoteMount::mount(dest, QProcess::splitCommand(host.options), remoteRoot);
        if (!m.ok) {
            m_filePicker->showUnavailable(remoteRoot, m.error);
            return;
        }
        m_filePicker->setRemoteMapping(remoteRoot, m.localPath);
        m_filePicker->open(m.localPath);
        return;
    }
    m_filePicker->clearRemoteMapping();
    const QString root = relative ? cwd() : QDir::rootPath();
    if (m_filePicker) m_filePicker->open(root);
}

void MainWindow::onPathSelected(const QString &path) {
    QString insert = path;
    if (m_filePickerRelative) {
        const QString rel = relativeToCwd(cwd(), path);
        if (!rel.isEmpty() && !rel.startsWith(QLatin1String(".."))) insert = QStringLiteral("./") + rel;
    }
    // m_filePickerColumn is just after the inserted "/"; the "/" itself (and a
    // "." before it for "./") is replaced along with the path.
    m_chat->insertPathAt(qMax(0, m_filePickerColumn - 1), insert, m_filePickerRelative);
}
