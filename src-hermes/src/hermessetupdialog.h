#pragma once

#include <QDialog>
#include <functional>

#include "hermessetup.h"

class QButtonGroup;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QTimer;
class InstallProcess;

// First-run "Set up Hermes Agent" dialog. It shows what was detected and asks
// before anything is installed or changed. With an existing Hermes the default
// is to use it exactly as it is.
//
// Installing: the official installer runs in a terminal when there is one (so
// every step can be seen and answered), otherwise inside the dialog with its
// output streamed and a Cancel button. Either way the dialog watches for the
// new hermes and continues on its own once it appears — nothing is pinned, so
// `hermes update` keeps working.
class HermesSetupDialog : public QDialog {
    Q_OBJECT
public:
    enum class Option { UseExisting, ChooseExecutable, InstallSeparate, InstallOfficial, InstallIntoExistingData };

    HermesSetupDialog(const HermesSetup::Environment &env, const HermesSetup::Detection &detection,
                      QWidget *parent = nullptr);
    ~HermesSetupDialog() override;

    Option selectedOption() const;
    void selectOption(Option option);
    bool isOptionAvailable(Option option) const;
    bool isOptionEnabled(Option option) const;
    QString commandPreview() const;
    QString executablePath() const;
    void setExecutablePath(const QString &path);
    QString separateRoot() const;
    void setSeparateRoot(const QString &path);
    const HermesSetup::Detection &detection() const { return m_detection; }
    HermesSetup::Choice savedChoice() const { return m_saved; }
    bool installerStarted() const { return m_installerStarted; }
    // The installer ran from this dialog and Hermes appeared: provider setup
    // is the natural next step (the in-app install skips Hermes's own wizard).
    bool installedNow() const { return m_installedNow; }
    bool installRunning() const;
    QString statusText() const;
    QString logText() const;
    // "Include the existing API keys and provider settings?" — shown when the
    // environment (or config.yaml) carries keys/provider settings. Checkbox
    // state + a test seam to set it.
    bool includeExistingChecked() const;
    void setIncludeExisting(bool on);
    QStringList detectedKeyNames() const { return m_detection.allKeyNames(); }
    QString detectedProvider() const { return m_detection.provider; }
    QString includeError() const { return m_includeError; }

    // Re-run detection (after the installer finishes).
    void recheck();
    // Stop an in-app install.
    void cancelInstall();

    // Test hooks. A custom terminal launcher implies a terminal is available.
    void setInstallerLauncher(std::function<bool(const HermesSetup::InstallCommand &, QString *)> launcher);
    // The running terminal install's exit-status file (tests write it).
    QString terminalStatusFile() const { return m_statusFile; }
    void setTerminalAvailable(bool available);
    // Replaces the in-app script (the real one downloads the official installer).
    void setInAppScriptOverride(const QString &script);
    // How often the dialog looks for the new hermes while a terminal install runs.
    void setPollInterval(int ms);
    // Replaces the "Install Hermes?" confirmation (returns true to go ahead).
    void setConfirmHandler(std::function<bool(const QString &title, const QString &text)> confirm);

    // Show the dialog when HermesSetup::shouldPrompt() says so. Returns the
    // dialog's outcome; *installedNow tells whether Hermes was just installed.
    static HermesSetup::Choice runIfNeeded(QWidget *parent = nullptr, bool *installedNow = nullptr);

public slots:
    void reject() override;

private:
    void build();
    void rebuildDetails();
    void updateState();
    void onContinue();
    void onSkip();
    bool startInstaller(const HermesSetup::InstallCommand &cmd);
    void startInAppInstall(const HermesSetup::InstallCommand &cmd);
    void onInAppFinished(int code, bool cancelled, const QString &error);
    bool hermesAppeared();
    // Terminal install: read the wrapper's status file. `clicked` = the user
    // pressed Check again (may continue before the installer ends, after a
    // second click).
    void checkTerminalInstall(bool clicked);
    void installFailed(const QString &message);
    void succeed(HermesSetup::Choice choice);
    void setStatus(const QString &text, bool error = false);
    void setInstalling(bool installing);
    QRadioButton *radio(Option o) const;
    bool sandboxed() const { return !m_env.sandboxRoot.isEmpty(); }

    HermesSetup::Environment m_env;
    HermesSetup::Detection m_detection;
    HermesSetup::Choice m_saved = HermesSetup::Choice::None;
    bool m_installerStarted = false;
    bool m_installedNow = false;
    Option m_pendingInstall = Option::InstallOfficial;
    std::function<bool(const HermesSetup::InstallCommand &, QString *)> m_launcher;
    std::function<bool()> m_terminalAvailable;
    std::function<bool(const QString &, const QString &)> m_confirm;
    bool confirmInstall(const HermesSetup::InstallCommand &cmd, bool separate);
    QString existingHermesAt(Option option) const;
    QString m_inAppOverride;
    InstallProcess *m_runner = nullptr;
    QTimer *m_poll = nullptr;
    QString m_statusFile;            // the running terminal install's exit-status file
    bool m_continueEarlyArmed = false;

    QLabel *m_summary = nullptr;
    QWidget *m_details = nullptr;
    QWidget *m_choices = nullptr;
    QButtonGroup *m_group = nullptr;
    QLineEdit *m_exePath = nullptr;
    QLineEdit *m_rootPath = nullptr;
    QCheckBox *m_consent = nullptr;
    QCheckBox *m_includeKeys = nullptr;
    QLabel *m_keysNote = nullptr;
    bool m_includeTouched = false;
    QString m_includeError;
    QLabel *m_preview = nullptr;
    QLabel *m_status = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QPushButton *m_continue = nullptr;
    QPushButton *m_skip = nullptr;
    QPushButton *m_cancel = nullptr;
};
