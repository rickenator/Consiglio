#include <QMap>
#pragma once

#include <QDialog>
#include <QWidget>

#include "hermesconfig.h"
#include "localprovider.h"
#include "providerstate.h"

class QButtonGroup;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

// Lists Consiglio's config.yaml backups and restores one (behind a confirm).
class ConfigBackupsDialog : public QDialog {
    Q_OBJECT
public:
    explicit ConfigBackupsDialog(QWidget *parent = nullptr);
    void reload();
    int count() const;
    void select(int row);
    // Restore the selected backup: confirm, back up the current file, copy.
    bool restoreSelected();
    QString statusText() const;

signals:
    void restored(const QString &backupPath);

private:
    QListWidget *m_list = nullptr;
    QPushButton *m_restore = nullptr;
    QLabel *m_status = nullptr;
    QList<HermesConfig::Backup> m_backups;
};

// "Connect a local model": find an OpenAI-compatible server, prove it lists
// models, and point Hermes at one — through HermesConfig, so the user sees
// key/old/new and confirms, and config.yaml is backed up first.
class LocalProviderPanel : public QWidget {
    Q_OBJECT
public:
    explicit LocalProviderPanel(QWidget *parent = nullptr);

    QString url() const;
    void setUrl(const QString &url);
    void selectPreset(const QString &id);
    QString selectedModel() const;
    // The canonical identity of the current URL + model selection (provider,
    // model, normalized endpoint, context length) used for Hermes default apply.
    ModelRef selectedModelRef() const;
    QStringList models() const;
    QString statusText() const;
    QString currentText() const;
    bool busy() const { return m_busy; }
    // Recent servers (checked/applied or Hermes's current endpoint).
    QStringList rememberedUrls() const;
    int rememberedCount() const;
    QString rememberedUrl(int index) const;
    void chooseRemembered(int index);   // fill URL and check it
    // Servers found by the last Detect, in the order shown in the selector.
    // Every successful server is listed (ones with models first, then servers
    // that answered with no models loaded); selecting one fills URL, models,
    // context lengths and enables/disables Use This Model for that server.
    int foundServerCount() const;
    QStringList foundServerUrls() const;
    QString foundServerLabel(int index) const;
    void chooseFoundServer(int index);  // apply a found server without another probe
    int currentFoundServer() const;
    // True when Consiglio can read/write Hermes config on this machine (Hermes
    // is installed and the host is local). Probing still works without it.
    bool available() const { return m_available; }
    bool hermesReady() const { return m_hermesReady; }
    // Override the Detect sweep options (explicit targets/timeouts/cap).
    // Defaults scan this computer's presets plus lanHosts() x candidatePorts().
    void setDetectOptions(const LocalProvider::DetectOptions &options) { m_detectOptions = options; }

public slots:
    void check();          // GET <url>/models
    void detect();         // probe every preset
    void apply();          // write via HermesConfig
    void refreshCurrent(); // what Hermes uses now
    void refreshHostState(); // host switched local<->remote: refresh scope + availability
    void openBackups();
    void checkCurrent();   // check the endpoint Hermes is configured to use

signals:
    void applied(const QString &model, const QString &baseUrl);
    void restored();
    void setupRequested();

protected:
    void showEvent(QShowEvent *e) override;

private:
    void setStatus(const QString &text, const QString &role);
    void setBusy(bool busy, const QString &activity = QString());
    void updateButtons();
    void rebuildRemembered();
    void applyFoundResult(const LocalProvider::ProbeResult &best);
    // Replace the found-servers selector with `results` and select the default
    // (current endpoint, else first server with models, else first found).
    void setFoundResults(const QList<LocalProvider::ProbeResult> &results);
    int foundIndexForUrl(const QString &url) const;
    static QString foundLabel(const LocalProvider::ProbeResult &r);
    static QStringList resultNames(const QList<LocalProvider::ProbeResult> &results);

    QButtonGroup *m_presets = nullptr;
    QLineEdit *m_url = nullptr;
    QLabel *m_hint = nullptr;
    QPushButton *m_check = nullptr;
    QPushButton *m_detect = nullptr;
    QComboBox *m_remembered = nullptr;
    QWidget *m_rememberedRow = nullptr;
    QWidget *m_foundRow = nullptr;
    QComboBox *m_found = nullptr;
    QList<LocalProvider::ProbeResult> m_foundResults;
    bool m_foundUserChosen = false;
    bool m_applyingFoundResult = false;   // avoids manual-preset reset while filling a found server
    bool m_manualServerChoice = false;    // user typed/picked a server; scan refreshes must not overwrite it
    bool m_manualModelChoice = false;     // user picked a model; found-server refresh must not overwrite it
    QComboBox *m_model = nullptr;
    QPushButton *m_apply = nullptr;
    QPushButton *m_backups = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_busyIndicator = nullptr;
    QTimer *m_busyTimer = nullptr;
    int m_busyStep = 0;
    QString m_busyActivity;
    QLabel *m_contextWarning = nullptr;
    QLabel *m_mismatchWarning = nullptr;
    void updateMismatchWarning();
    QMap<QString, qint64> m_contexts;
    void updateContextWarning();
    QLabel *m_current = nullptr;
    QPushButton *m_checkCurrent = nullptr;
    QLabel *m_unavailable = nullptr;
    QPushButton *m_setup = nullptr;
    QString m_checkedUrl;
    QString m_currentBaseUrl;
    LocalProvider::DetectOptions m_detectOptions;
    int m_detectGeneration = 0;
    bool m_busy = false;
    // True while the Detect sweep is the thing keeping m_busy set. A running
    // scan must not freeze the found/recent selectors, the model list or Use
    // This Model: the user picks a host as soon as it shows up, and Check or
    // Apply supersedes the scan (new m_detectGeneration).
    bool m_scanning = false;
    bool m_available = true;
    bool m_hermesReady = true;
    bool m_currentLoaded = false;
    bool m_autoDetected = false;
    void applyHostState();
};

class LocalProviderDialog : public QDialog {
    Q_OBJECT
public:
    explicit LocalProviderDialog(QWidget *parent = nullptr);
    LocalProviderPanel *panel() const { return m_panel; }

signals:
    void applied(const QString &model, const QString &baseUrl);
    void restored();
    void cloudSetupRequested();
    void setupRequested();

private:
    LocalProviderPanel *m_panel;
};
