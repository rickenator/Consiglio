#pragma once

#include <QHash>
#include <QLabel>
#include <memory>
#include <QMainWindow>
#include <QMap>
#include <QSet>
#include <QPointer>
#include <QProgressBar>
#include <QTimer>
#include <QToolButton>
#include "acpclient.h"
#include "chatpane.h"
#include "commandcatalog.h"
#include "commandpalette.h"
#include "commandui.h"
#include "filepicker.h"
#include "filepane.h"
#include "fontsettings.h"
#include "hostmanager.h"
#include "sessionrail.h"

class QComboBox;
class QDialog;
class QHBoxLayout;
class QMenu;
class QScrollArea;
class QStackedWidget;
class QToolBar;
class SettingsDialog;
namespace ui { class StatusDot; class Sparkline; class ElidedLabel; }

// The main window.
//
//   ┌ menu bar: File · Session · Hermes · View · Help ─────────────────────┐
//   ├ toolbar: ☰ · New · model ▾ · reasoning ▾ · edits ▾ ……… Commands ⚙ ──┤
//   │ rail │ banner / conversation / empty state                          │
//   │      │ composer                                                      │
//   └ status: ● state ………………… model · context ▬▬ · 0:04 · tokens ───────────┘
//
// Every Hermes slash command is reachable from the menus (grouped), the
// command palette (Ctrl+K) and the composer ("/"). The list comes from
// Hermes itself (CommandCatalog), so commands a `hermes update` adds show up
// without a Consiglio release. Hermes setup and config live in Settings.
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    struct Options {
        QString executable;      // "" = resolve (override setting, $HERMES_BIN, PATH)
        bool autoLaunch = true;  // connect to Hermes on construction
        bool centerOnScreen = true;
        // Hermes was installed just before this window opened (first run):
        // offer provider setup once connected.
        bool offerProviderSetup = false;
    };
    explicit MainWindow(QWidget *parent = nullptr);
    MainWindow(const Options &options, QWidget *parent = nullptr);
    ~MainWindow() override;

    // ── Introspection / automation (tests, screenshot tour) ─────────────
    AcpClient *client() { return m_client; }
    CommandCatalog *catalog() { return &m_catalog; }
    ChatPane *chat() const { return m_chat; }
    // Session tabs (one Hermes session + ChatPane + AcpClient each).
    int tabCount() const { return m_tabs.size(); }
    int activeTabIndex() const { return m_activeTab; }
    void activateTab(int index);
    QString tabTitle(int index) const;
    QString tabStatus(int index) const;
    // True while a restored tab is waiting to be activated, or is spawning
    // and reopening its saved session.
    bool tabRestoring(int index) const;
    AcpClient *tabClient(int index) const;
    ChatPane *tabChat(int index) const;
    QWidget *tabStrip() const { return m_tabStrip; }
    QWidget *tabButton(int index) const;
    // New Session / Ctrl+N: fresh session in a new tab (reuses a pristine
    // initial tab so the first session doesn't leave an empty one behind).
    bool newTab();
    // Close a tab (asks first when its turn is running). Closing the last tab
    // closes the window.
    bool closeTab(int index);
    // Rename a tab's Hermes session through the real /title command UI
    // (prefilled with its current title).
    void renameTab(int index);
    // The tab's right-click menu (Rename…, Close, Close Other Tabs, Close All Tabs).
    QMenu *createTabMenu(int index);
    FilePane *filesPane() const { return m_files; }
    SessionRail *rail() const { return m_rail; }
    CommandPalette *palette() const { return m_palette; }
    QToolBar *toolbar() const { return m_toolbar; }
    QMenu *hermesMenu() const { return m_hermesMenu; }
    QMenu *sessionMenu() const { return m_sessionMenu; }
    QList<QComboBox *> configCombos() const { return m_configCombos.values(); }
    QComboBox *configCombo(const QString &configId) const { return m_configCombos.value(configId); }
    QString stateText() const;
    QAction *action(const QString &id) const { return m_actions.value(id); }
    QStringList actionIds() const { return m_actions.keys(); }
    QList<QPair<QString, QString>> shortcutList() const;

    void connectToHermes();
    void startNewSession();
    // Send a slash command (or any prompt) as if typed. Starts a session
    // first when none is open.
    bool runCommand(const QString &line);
    // What a menu item does: run directly, or open the command's dialog.
    void triggerCommand(const QString &name, const QString &prefill = QString());
    SettingsDialog *openSettings(const QString &page = QString());
    // The first-run setup dialog (Install Hermes, use another hermes, …),
    // opened window-modal. Reconnects when it ends with a choice.
    class HermesSetupDialog *openHermesSetup();
    // No hermes executable resolves for the local host (shown as "Hermes
    // isn't installed" with an Install action, not as a crash).
    bool hermesMissing() const { return m_hermesMissing; }
    // "Connect a local model" (window-modal); also offers Hermes's cloud setup.
    class LocalProviderDialog *openProviderSetup();
    // Hermes answered but has no AI provider (hermes status, an empty model
    // list, or its own "not connected to any provider" reply).
    bool noProvider() const { return m_noProvider; }
    // Build (but don't exec) dialogs — used by the screenshot tour.
    QDialog *createCommandDialog(const QString &name, const QString &prefill = QString());
    class WorkspacePicker *createWorkspacePicker(QWidget *parent = nullptr);
    void openWorkspacePicker();
    void applyWorkspace(const QString &dir, const HostProfile &host);
    void refreshFilesForWorkspace();
    // Seed an already-built command dialog the same way opening it from the menu would.
    void seedCommandDialog(class CommandHostDialog *dialog);
    // Connect a command dialog's Save/Refresh to Hermes and seed it: what
    // opening it from a menu does, minus exec() (tests drive it directly).
    void wireCommandDialog(class CommandHostDialog *dialog);
    bool openDialogForTypedCommand(const QString &text);
    void runCommandCli(class CommandHostDialog *dialog, const CommandApplyRequest &request);
    // Consiglio's own prompt queue (the Queue dialog), oldest first.
    QStringList promptQueue() const { return m_promptQueue; }
    void refreshCommands();

signals:
    void activeTabChanged(int index);
    void tabCountChanged(int count);

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void onPromptSubmitted(const QString &text);
    void onSessionStarted(const QString &cwd);
    void onStopRequested();
    void onResumeRequested(const QString &sessionId, const QString &cwd);
    void onConnected();
    void onSessionsListed(QList<AcpClient::SessionInfo> sessions);
    void onReady();
    void onError(const QString &message);
    void onMessageChunk(const QString &text);
    void onThoughtChunk(const QString &text);
    void onToolCallStarted(const QString &id, const QString &title, const QString &kind);
    void onToolCallUpdated(const QString &id, const QString &status, const QString &output);
    void onContextUsage(int used, int size);
    void onSessionTitle(const QString &title);
    void onCommandsUpdated();
    void onTurnCompleted(const QString &stopReason, qint64 inputTokens, qint64 outputTokens);
    void onProcessExited(int code);
    void onTurnFailed(const QString &message);
    void onSessionFailed(const QString &message);
    void onPermissionRequested(const AcpClient::PermissionRequest &request);
    void onPermissionCancelled(const QString &key);
    void onAgentRestarting(int attempt, int delayMs);
    void onAgentRestartFailed(const QString &message);
    void onAgentVersionChanged(const QString &oldVersion, const QString &newVersion);
    void onSessionRestored(const QString &sessionId);
    void onQuietCommandFinished(const QString &command, const QString &output, bool ok, int token);
    void onPaletteAction(const QString &id);
    void onTimerTick();
    // File picker: "/" at a non-first position opens it; a chosen path is
    // inserted back into the composer at the recorded cursor column.
    void onFilePathRequested(int column, bool relative);
    void onPathSelected(const QString &path);

private:
    enum class Conn { Connecting, Connected, Reconnecting, Failed };

    // Everything one session tab owns. The active tab's state is mirrored in
    // MainWindow's members (the single-session code keeps using those); hidden
    // tabs update their own copy + ChatPane directly from their signals.
    struct Tab {
        AcpClient *client = nullptr;
        ChatPane *chat = nullptr;
        QPointer<QWidget> button;       // tab-strip frame
        QPointer<QWidget> dot;          // ui::StatusDot in the strip
        QPointer<QWidget> label;        // ui::ElidedLabel title
        Conn conn = Conn::Connecting;
        QString connError;
        QString cwd;
        QString title;
        QString lastCommand;
        QString pendingPrompt;
        bool pendingDisplay = true;
        QString pendingTitle;
        bool busy = false;
        bool active = false;
        bool opening = false;
        bool noProvider = false;
        bool error = false;             // last turn failed (cleared on next turn)
        QString errorMessage;
        qint64 streamedChars = 0;
        qint64 turnStartMs = 0;
        qint64 turnLogOffset = -1;
        QString tokensText;
        QString tokensTip;
        QString timerText;
        int contextUsed = 0;
        int contextSize = 0;
        QString providerProblem;
        QString providerProblemAction;
        int pendingOpen = 0;            // 0 none, 1 new session, 2 resume
        QString pendingResumeId;
        QString pendingCwd;
        int approvals = 0;              // pending permission prompts for this tab
        bool everOpened = false;
        bool alive = true;
        // Persisted-session restore.
        bool restoring = false;
        bool lazy = false;              // restored placeholder, client not launched yet
        QString restoreId;
        QString resumeTitle;
    };

    void init(const Options &options);
    void setupUI();
    void setupTabStrip();
    void setupActions();
    void setupMenuBar();
    void setupToolbar();
    void setupStatusBar();
    std::shared_ptr<Tab> activeTabShared() const;
    Tab *activeTab() const;
    std::shared_ptr<Tab> tabAt(int index) const;
    int indexOfTab(const Tab *tab) const;
    std::shared_ptr<Tab> findTabByClient(AcpClient *client) const;
    bool isActiveTab(const Tab *tab) const;
    std::shared_ptr<Tab> createTab(const QString &dir);
    void startTabClient(const std::shared_ptr<Tab> &tab);
    void resetTabsForHostSwitch();
    void wireTab(const std::shared_ptr<Tab> &tab);
    void wireChat(const std::shared_ptr<Tab> &tab);
    void wireClient(const std::shared_ptr<Tab> &tab);
    void addTabButton(const std::shared_ptr<Tab> &tab);
    void updateTabChrome(Tab *tab);
    void updateAllTabChromes();
    void ensureActiveTabVisible();
    void revealActiveTab();
    QString tabDotState(const Tab *tab) const;
    void syncActiveTab();
    void loadTabState(Tab *tab);
    void saveActiveTabState();
    void closeTabCleanup(const std::shared_ptr<Tab> &tab);
    void openNewSessionOnTab(const std::shared_ptr<Tab> &tab, const QString &dir);
    void openResumeOnTab(const std::shared_ptr<Tab> &tab, const QString &sessionId, const QString &dir);
    void resumeInNewTab(const QString &sessionId, const QString &dir);
    void onTabConnected(const std::shared_ptr<Tab> &tab);
    void onTabReady(const std::shared_ptr<Tab> &tab);
    void onTabError(const std::shared_ptr<Tab> &tab, const QString &message);
    void onTabMessageChunk(const std::shared_ptr<Tab> &tab, const QString &text);
    void onTabToolCallStarted(const std::shared_ptr<Tab> &tab, const QString &id, const QString &title, const QString &kind);
    void onTabTurnCompleted(const std::shared_ptr<Tab> &tab, const QString &stopReason, qint64 inputTokens, qint64 outputTokens);
    void onTabTurnFailed(const std::shared_ptr<Tab> &tab, const QString &message);
    void onTabSessionFailed(const std::shared_ptr<Tab> &tab, const QString &message);
    void onTabProcessExited(const std::shared_ptr<Tab> &tab, int code);
    void onTabPermissionRequested(const std::shared_ptr<Tab> &tab, const AcpClient::PermissionRequest &request);
    void onTabAgentRestarting(const std::shared_ptr<Tab> &tab, int attempt, int delayMs);
    void onTabAgentRestartFailed(const std::shared_ptr<Tab> &tab, const QString &message);
    void onTabSessionRestored(const std::shared_ptr<Tab> &tab, const QString &sessionId);
    void cancelTabPermission(AcpClient *client, const QString &key);
    void showTabMenu(const std::shared_ptr<Tab> &tab, const QPoint &globalPos);
    // Open tabs' Hermes session ids, order and active tab survive a restart.
    struct RestoreEntry { QString id, cwd, title; };
    void persistTabs();
    void clearPersistedTabs();
    QList<RestoreEntry> readRestoreEntries(int *activeIndex) const;
    void maybeRestoreTabs();
    void collapseRestoredTabs();
    void activateLazyTab(const std::shared_ptr<Tab> &tab);
    void handleRestoreSuccess(const std::shared_ptr<Tab> &tab);
    void handleRestoreFailure(const std::shared_ptr<Tab> &tab);
    void resetTabToPristine(const std::shared_ptr<Tab> &tab);
    void updateContextDisplay(int used, int size);
    void clearContextDisplay();
    QString permKey(AcpClient *client, const QString &requestKey) const;
    QAction *makeAction(const QString &id, const QString &text, const QString &icon,
                        const QKeySequence &shortcut, const QString &tip);
    void startSession(const QString &cwd);
    void resumeSession(const QString &sessionId, const QString &cwd, const QString &knownTitle = QString());
    void openPalette(const QString &query = QString(), bool fromComposer = false);
    // Slash suggestion menu anchored above the composer (composer keeps focus
    // and owns the text). Only shown while the composer holds a command line.
    void updateComposerCommandMenu();
    void closeComposerCommandMenu();
    bool composerLineIsCommand(const QString &firstLine) const;
    void stopSession();
    void refreshSessionList();
    bool isPristine(const Tab *tab) const;
    void setActive(bool active);
    void updateUiState();
    void updateEmptyState();
    void updateModelLabel();
    void updateActionStates();
    void rebuildCommandMenus();
    QList<CommandCatalog::Command> unlistedNativeCommands(const QString &groupId) const;
    void rebuildConfigCombos();
    void rememberClientConfig(AcpClient *client);
    void applyRememberedConfig(const std::shared_ptr<Tab> &tab);
    void rebuildPalette();
    void addCommandToMenu(QMenu *menu, const CommandCatalog::Command &cmd);
    void startDiscovery(bool force);
    void sendOrQueue(const QString &text, bool display);
    QString cwd() const;
    void beginTurnUi();
    void endTurnUi();
    void showToast(const QString &text, int ms = 4000);
    void restyle();
    void applyZoom(double delta);
    // Redraw the status-bar context trend from the session's recorded samples.
    void updateContextTrend();
    void openFilesPanel();
    void updateResponsive();   // fit the chrome to the window width (no clipped toolbar)
    bool handleCommandAppLink(const CommandPlan &plan);
    void seedCommandHost(class CommandHostDialog *dialog);
    void applyCommandHost(class CommandHostDialog *dialog, const CommandApplyRequest &request);
    // /model with “Make this the Hermes default for new sessions” ticked:
    // persist through ProviderState::applyHermesDefault (confirm + backup +
    // ConfigHistory + global propagation), not a Hermes slash command.
    bool beginModelGlobalPersist(class CommandHostDialog *dialog, const QString &value);
    bool exportConversation(const QString &format, const QString &filename, bool redact,
                            QString *path, QString *error) const;
    void finishCommandHostQuiet(const QString &command, const QString &output, bool ok);
    // Consiglio's own prompt queue (the Queue dialog): one prompt goes out,
    // visibly, each time a turn finishes normally.
    void pumpPromptQueue();
    QStringList m_promptQueue;
    // The executable a local launch/restart should use right now: --hermes
    // when given, else the latest saved Settings override (or automatic).
    QString currentLocalExecutable() const;
    // /branch through ACP session/fork.
    QPointer<CommandHostDialog> m_forkDialog;
    QString m_forkTitle;
    bool m_forkStay = false;
    QString m_pendingTitle;      // /title for the session being opened (a new branch)

    AcpClient *m_client = nullptr;   // active tab's client (owned by its Tab)
    CommandCatalog m_catalog;
    ChatPane *m_chat = nullptr;
    QList<std::shared_ptr<Tab>> m_tabs;
    int m_activeTab = -1;
    QWidget *m_tabStrip = nullptr;
    QLabel *m_tabCaption = nullptr;
    QScrollArea *m_tabScroll = nullptr;
    QWidget *m_tabRow = nullptr;
    QHBoxLayout *m_tabRowLayout = nullptr;
    QToolButton *m_newTabBtn = nullptr;
    QStackedWidget *m_stack = nullptr;
    QString m_launchExe;             // what new tab processes launch
    QString m_remoteDest;
    QString m_remoteExe;
    QStringList m_remoteOpts;
    SessionRail *m_rail = nullptr;
    CommandPalette *m_palette = nullptr;
    FilePicker *m_filePicker = nullptr;
    FilePane *m_files = nullptr;
    FontSettings m_fonts;
    QPointer<SettingsDialog> m_settings;
    QString m_executable;

    // Chrome.
    QToolBar *m_toolbar = nullptr;
    QMenu *m_sessionMenu = nullptr;
    QMenu *m_hermesMenu = nullptr;
    QMenu *m_recentMenu = nullptr;
    QList<QAction *> m_dynamicSessionActions;
    QAction *m_configAnchor = nullptr;       // toolbar position for config combos
    QList<QAction *> m_configActions;        // toolbar widgets for combos
    QHash<QString, QComboBox *> m_configCombos;
    // Last toolbar picker catalogue surfaced by any tab. Session/resume may
    // answer without one; a resumed tab reuses this so its pickers stay put.
    QList<AcpClient::ConfigOption> m_lastConfigOptions;
    QList<AcpClient::SessionMode> m_lastSessionModes;
    QString m_lastCurrentMode;
    QStringList m_lastModels;
    QString m_lastModelId;
    QHash<QString, QAction *> m_actions;     // by id
    bool m_railAutoHidden = false;           // rail hidden because the window is narrow
    bool m_compactStatus = false;            // status bar showing only primary info

    // Status bar widgets.
    ui::StatusDot *m_stateDot = nullptr;
    ui::ElidedLabel *m_stateLabel = nullptr;
    QLabel *m_sandboxBadge = nullptr;
    ui::ElidedLabel *m_modelLabel = nullptr;
    QLabel *m_contextLabel = nullptr;
    QProgressBar *m_contextBar = nullptr;
    // Context trend for this session, drawn from Hermes's own usage numbers.
    ui::Sparkline *m_contextSpark = nullptr;
    QLabel *m_timerLabel = nullptr;
    QLabel *m_tokensLabel = nullptr;

    QTimer *m_turnTimer = nullptr;
    qint64 m_turnStartMs = 0;
    bool m_busy = false;
    bool m_active = false;   // a session is currently live
    bool m_opening = false;  // session/new or resume in flight
    Conn m_conn = Conn::Connecting;
    QString m_connError;
    bool m_hermesMissing = false;
    bool m_offerProviderSetup = false;   // just installed: suggest a provider once connected
    QPointer<class HermesSetupDialog> m_setupDialog;
    QPointer<class LocalProviderDialog> m_providerDialog;
    bool m_noProvider = false;
    bool m_awaitingTerminalSetup = false;   // a provider wizard is open in a terminal
    QString m_terminalSetupStatus;          // exit status file of that wizard (POSIX)
    QTimer *m_terminalSetupPoll = nullptr;
    QString m_providerProblem;              // a failed turn's real cause, shown in a banner
    QString m_providerProblemAction;        // "app:restart" or "app:configure-provider"
    QTimer *m_stallTimer = nullptr;         // no output yet from the model
    qint64 m_turnLogOffset = -1;            // size of Hermes's errors.log when the turn began
    int m_providerCheckSeq = 0;
    void watchTerminalSetup(const QString &statusFile);
    void checkTerminalSetup();
    void diagnoseTurnFailure(const QString &shown);
    void checkEndpointDuringTurn();
    void checkProvider();
    void checkProviderForTab(const std::shared_ptr<Tab> &tab);
    void setNoProvider(bool none);
    void providerApplied(const QString &model, const QString &baseUrl);
    void configRestored();
    void onGlobalDefaultApplied(const QString &source);
    void openCloudProviderSetup();
    qint64 m_streamedChars = 0; // chars of answer text streamed this turn (for est. tok/s)
    QString m_cwd;
    QString m_sessionTitle;  // last title reported by the active session
    QHash<QString, QString> m_sessionTitles;  // session id -> title from session/list
    bool m_turnError = false;        // the active tab's last turn failed
    QString m_turnErrorText;
    bool m_slashPaletteFromComposer = false;
    QString m_lastCommand;   // slash command of the turn in flight ("" = prompt)
    QString m_pendingPrompt; // sent once the session being opened is ready
    bool m_pendingDisplay = true;
    int m_sessionCount = 0;
    QString m_discoveredVersion;  // agent version the catalog was refreshed for this run
    int m_discoveryPages = 0;
    int m_filePickerColumn = 0; // cursor column where the "/" that opened the picker was typed
    bool m_filePickerRelative = false; // true when the user typed "./" (current directory)
    struct PermissionBinding { QPointer<QDialog> dialog; QPointer<AcpClient> client; };
    QMap<QString, PermissionBinding> m_permissionDialogs; // open approval prompts by client+request key
    QPointer<CommandHostDialog> m_commandUi;
    QString m_pendingConfigId;
    QString m_activeHostId;          // last host seen by connectToHermes (switch detection)
    QString m_pendingPersistLine;
    bool m_pendingPersistAsHermesDefault = false;
    QString m_pendingPersistValue;
    QStringList m_pendingQuietLines;
    QSet<int> m_commandUiQuietTokens;
    QSet<int> m_discoveryQuietTokens;
    bool m_pendingKeepOpen = false;
    bool m_pendingReseedAfter = true;
    // A quiet apply saved before the new session was ready (e.g. /approvals
    // from a not-yet-started session); sent once session/new answers.
    bool m_waitingSessionForCommand = false;
    enum class CommandUiWait { None, Seed, Apply, Persist, ModelGlobal } m_commandUiWait = CommandUiWait::None;

    int m_restoreDropped = 0;
    bool m_restoreDone = false;
    bool m_restoring = false;
    bool m_suppressPersist = false;
};

