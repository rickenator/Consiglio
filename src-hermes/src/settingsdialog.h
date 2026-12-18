#pragma once

#include <QDialog>
#include <QPair>
#include <QPointer>
#include <QList>
#include <functional>
#include "confighistory.h"
#include "hostmanager.h"
#include "theme.h"

class AcpClient;
class FontSettings;
class QCheckBox;
class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QVBoxLayout;
class QButtonGroup;
namespace ui { class Spinner; class StatusDot; }

// Preferences + everything about the Hermes install, in one place:
//   Appearance     theme, interface size, conversation text sizes
//   Session        the live session's config options (model, reasoning,
//                  approvals… whatever Hermes advertises)
//   Hermes Agent   connection, version, executable, restart, updates,
//                  provider setup, doctor
//   Connection     which host runs Hermes: this machine, or a saved SSH host
//   Model provider connect Ollama / LM Studio / llama.cpp / any OpenAI-
//                  compatible server (confirm, backup, rollback)
//   Local model    a small llama.cpp model, so the chain works with no LLM
//                  (Linux x86_64 with systemd only)
//   Configuration  `hermes config show`, rendered; set a value; open the file
//   Shortcuts      every keyboard shortcut
class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(AcpClient *client, FontSettings *fonts, QWidget *parent = nullptr);

    void showPage(const QString &id);   // "appearance", "session", "agent", "connection", "config", "shortcuts"
    QString currentPage() const;
    void setShortcuts(const QList<QPair<QString, QString>> &shortcuts);
    // Open the Hermes Agent page and run `hermes update --check` (menu item,
    // /update command and the page's own Check for Updates button).
    void checkForUpdates();
    // Load `hermes config show` now instead of on first view (tests, screenshots).
    void loadConfiguration();
    bool configurationLoaded() const { return m_configLoaded; }

    // Config Versions page (history / diff / restore) — public for tests.
    void refreshConfigHistory();
    int configHistoryCount() const;
    void selectConfigHistory(int row);
    bool restoreSelectedConfigHistory();
    QString configHistoryStatus() const;
    QString configHistoryDiffText() const;

    // Staged draft (Save / Cancel paradigm):
    bool isDirty() const;
    // Persist every staged change in one QSettings sync + one ConfigHistory
    // commit. Returns false (and reverts previews/controls) when the backup
    // blocks the write or the dialog is unchanged.
    bool saveChanges();
    // Revert widgets, live previews and host draft to the persisted values.
    void revertDraft();
    // Discard-confirmation hook used by Cancel/Esc/close (tests replace it).
    using DiscardConfirmHandler = std::function<bool(QWidget *parent)>;
    static void setDiscardConfirmHandler(DiscardConfirmHandler handler);
    static DiscardConfirmHandler discardConfirmHandler();
    // Cancel/Esc/X all discard staged changes after confirming when dirty.
    void reject() override;

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

signals:
    void restartRequested();
    void executableChanged();
    void autoRestartChanged(bool enabled);
    // The remote (SSH) target changed; the next connection uses it.
    void connectionChanged();
    // Hermes's model settings were changed from here (after the user
    // confirmed), or a config backup was restored. New sessions use them.
    void providerChanged(const QString &model, const QString &baseUrl);
    void configRestored();
    void spellCheckChanged(bool enabled);
    // Emitted after a batch Save has persisted successful changes.
    void settingsSaved();

private:
    QWidget *buildFooter();
    void updateDirty();
    bool confirmDiscard();
    void fitToScreen();
    void updateCompactChrome();
    void fillHostCombo();
    void loadHostFields();
    int draftHostIndex(const QString &id) const;
    void showAppearancePreview();
    void showFontsPreview();
    QWidget *buildAppearance();
    QWidget *buildSession();
    QWidget *buildAgent();
    QWidget *buildConnection();
    QWidget *buildProvider();
    QWidget *buildLocalModel();
    QWidget *buildConfig();
    QWidget *buildConfigHistory();
    QWidget *buildShortcuts();
    QWidget *page(const QString &title, const QString &subtitle, QWidget **content, QVBoxLayout **layout);
    void rebuildSession();
    void refreshAgent();
    // Detect the existing Hermes environment, confirm (Cancel default), back
    // up config.yaml/.env, then run `hermes update --yes`.
    void confirmAndUpdateHermes();
    // Re-apply px()-based widths/sizes when the interface scale changes live.
    void restyle();
    void testConnection();
    void refreshLocalModel();
    void runLocalModelAction(const QString &action);
    void runToOutput(const QString &title, const QStringList &args, int timeoutMs = 120000,
                     std::function<void(int)> after = {}, const QString &note = QString());
    void renderConfig(const QString &output);
    void openTerminal(const QStringList &args);
    // Hermes's own wizard in a terminal: confirm + back up config.yaml first.
    void openHermesWizard(const QStringList &args);

    AcpClient *m_client;
    FontSettings *m_fonts;
    QListWidget *m_nav = nullptr;
    QStackedWidget *m_pages = nullptr;
    QStringList m_pageIds;
    QWidget *m_footer = nullptr;
    QLabel *m_footerHint = nullptr;
    bool m_screenFitted = false;

    // Appearance
    QButtonGroup *m_themeGroup = nullptr;
    QSlider *m_scale = nullptr;
    QLabel *m_scaleLabel = nullptr;
    QSpinBox *m_chatPx = nullptr;
    QSpinBox *m_thinkingPx = nullptr;
    QSpinBox *m_toolPx = nullptr;
    QList<QSpinBox *> m_fontSpins;
    double m_scaleAtLayout = 1.0;

    // Session
    QVBoxLayout *m_sessionLayout = nullptr;
    QWidget *m_sessionContent = nullptr;

    // Connection (which host runs Hermes)
    QComboBox *m_remoteHosts = nullptr;
    QPushButton *m_remoteAdd = nullptr;
    QPushButton *m_remoteRemove = nullptr;
    QLineEdit *m_remoteDestination = nullptr;
    QLineEdit *m_remoteOptions = nullptr;
    QLineEdit *m_remoteLauncher = nullptr;
    QLabel *m_remoteResult = nullptr;
    ui::Spinner *m_remoteSpinner = nullptr;

    // Local model
    QLabel *m_lmServer = nullptr;
    QLabel *m_lmModel = nullptr;
    QLabel *m_lmService = nullptr;
    QLabel *m_lmHermesDefault = nullptr;
    QLabel *m_lmProgress = nullptr;
    QPushButton *m_lmInstall = nullptr;
    QPushButton *m_lmStart = nullptr;
    QPushButton *m_lmStop = nullptr;
    QPushButton *m_lmUse = nullptr;
    QPushButton *m_lmRemove = nullptr;

    // Agent
    ui::StatusDot *m_agentDot = nullptr;
    QLabel *m_agentStatus = nullptr;
    QLabel *m_agentDetail = nullptr;
    QString m_agentError;
    QWidget *m_capsRow = nullptr;
    QLabel *m_resolved = nullptr;
    QLineEdit *m_override = nullptr;
    QCheckBox *m_autoRestart = nullptr;
    QLabel *m_authLabel = nullptr;
    QLabel *m_hermesDefault = nullptr;
    QLabel *m_hermesDefaultWarning = nullptr;
    QWidget *m_outputCard = nullptr;
    QLabel *m_outputTitle = nullptr;
    ui::Spinner *m_outputSpinner = nullptr;
    QPlainTextEdit *m_output = nullptr;
    QList<QPushButton *> m_cliButtons;

    // Config
    QVBoxLayout *m_configLayout = nullptr;
    QWidget *m_configSections = nullptr;
    QLabel *m_configState = nullptr;
    QLineEdit *m_setKey = nullptr;
    QLineEdit *m_setValue = nullptr;
    QLabel *m_setResult = nullptr;
    bool m_configLoaded = false;
    bool m_configLoading = false;

    // Config Versions
    QListWidget *m_chList = nullptr;
    QPlainTextEdit *m_chDiff = nullptr;
    QLabel *m_chStatus = nullptr;
    QLabel *m_chExcluded = nullptr;
    QPushButton *m_chRestore = nullptr;
    QPushButton *m_chSnapshot = nullptr;
    QList<ConfigHistory::Commit> m_chCommits;
    int m_chFallbackCount = 0;

    // Shortcuts
    QVBoxLayout *m_shortcutsLayout = nullptr;

    // Footer + staged draft.
    QLabel *m_dirtyLabel = nullptr;
    QPushButton *m_saveButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QCheckBox *m_spellCheck = nullptr;

    Theme::Mode m_baseMode = Theme::Mode::System;
    Theme::Mode m_draftMode = Theme::Mode::System;
    double m_baseScale = 1.0;
    double m_draftScale = 1.0;
    int m_baseChat = 16, m_baseThinking = 15, m_baseTool = 13;
    int m_draftChat = 16, m_draftThinking = 15, m_draftTool = 13;
    bool m_baseAutoRestart = true, m_draftAutoRestart = true;
    bool m_baseSpell = true, m_draftSpell = true;
    QString m_baseExecutable, m_draftExecutable;

    QList<HostProfile> m_baseHosts, m_draftHosts;
    QString m_baseActiveHost, m_draftActiveHost;
    bool m_syncing = false;
    bool m_saved = false;
};
