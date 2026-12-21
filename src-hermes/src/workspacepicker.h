#pragma once

#include <QDialog>
#include <QList>

#include "hostmanager.h"
#include "locations.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;

// "Connect to server…" — sshfs connection dialog (user space, no root).
// Batch-mode sshfs needs a key (`ssh-copy-id host` once); the error is shown
// verbatim when a mount fails.
class ConnectDialog : public QDialog {
    Q_OBJECT
public:
    struct Spec {
        QString destination;   // user@host or ssh-config alias
        QString remotePath;    // default "/"
        QString options;       // "-p N" when port != 22
        bool saveBookmark = true;
        QString label;
    };
    explicit ConnectDialog(QWidget *parent = nullptr);

    Spec spec() const { return m_spec; }
    void accept() override;

    // Test seams.
    QLineEdit *hostEdit() const { return m_host; }
    QLineEdit *userEdit() const { return m_user; }
    QSpinBox *portSpin() const { return m_port; }
    QLineEdit *pathEdit() const { return m_path; }
    QCheckBox *saveCheck() const { return m_save; }
    QPushButton *scanButton() const { return m_scan; }
    QComboBox *foundHostsCombo() const { return m_foundHosts; }
    QLabel *scanStatusLabel() const { return m_scanStatus; }
    // Probe these instead of LocalProvider::lanHosts() (tests / embedders).
    void setScanTargetsForTests(const QStringList &hosts, const QList<quint16> &ports);

private:
    void scanLocalNetwork();

    QLineEdit *m_host = nullptr;
    QLineEdit *m_user = nullptr;
    QSpinBox *m_port = nullptr;
    QLineEdit *m_path = nullptr;
    QCheckBox *m_save = nullptr;
    QPushButton *m_scan = nullptr;
    QLabel *m_scanStatus = nullptr;
    QComboBox *m_foundHosts = nullptr;
    QStringList m_scanHostsOverride;
    QList<quint16> m_scanPortsOverride;
    bool m_scanning = false;
    Spec m_spec;
};

// Unified workspace picker: a Locations browser (This Machine + remote hosts
// over sshfs) showing host badges and enforcing the Hermes host affinity rule.
// Replaces the local-only QFileDialog for the rail workspace button and
// app:workspace.
class WorkspacePicker : public QDialog {
    Q_OBJECT
public:
    struct Result {
        bool accepted = false;
        bool remote = false;
        bool switchToLocal = false;
        QString locationId;
        QString destination;
        QString remotePath;
        QString path;           // chosen path on its location
        QString workspacePath;  // path handed to Hermes (local mount or remote path)
        QString label;
    };

    explicit WorkspacePicker(const HostProfile &host, const QString &currentPath = QString(),
                             QWidget *parent = nullptr);

    Result result() const { return m_result; }
    const HostProfile &host() const { return m_host; }

    // Test seams / programmatic use.
    QListWidget *locationsList() const { return m_locations; }
    QListWidget *entriesList() const { return m_entries; }
    QString currentPath() const;
    bool isRemoteLocation() const { return m_currentRemote; }
    QString messageText() const;
    QPushButton *switchButton() const { return m_switch; }
    QPushButton *shareFleetButton() const { return m_shareFleet; }
    void selectLocationById(const QString &id);
    bool goToPath(const QString &path);     // path on the selected location
    void chooseCurrent();                   // evaluate affinity and accept when allowed
    QStringList locationLabels() const;

private slots:
    void onLocationChanged(int row);
    void onEntryActivated(class QListWidgetItem *item);
    void openConnectDialog();

private:
    void buildLocations();
    void showLocation(const Location &loc);
    void browseLocal(const QString &dir);
    void updateAffinityHint();
    void setMessage(const QString &text, bool error = false);
    void acceptSwitchToLocal();
    void shareCurrentOnFleet();

    HostProfile m_host;
    QList<Location> m_locationsData;
    Location m_current;
    QListWidget *m_locations = nullptr;
    QListWidget *m_entries = nullptr;
    QLabel *m_pathLabel = nullptr;
    QLabel *m_message = nullptr;
    QLineEdit *m_pathEdit = nullptr;
    QPushButton *m_switch = nullptr;
    QPushButton *m_shareFleet = nullptr;
    QPushButton *m_choose = nullptr;
    QPushButton *m_up = nullptr;
    bool m_currentRemote = false;
    QString m_localRoot;       // local mount root when remote
    QString m_remoteRoot;      // remote root mounted at m_localRoot
    QString m_localCurrent;    // current local directory being browsed
    QString m_remoteCurrent;   // current remote path (when remote)
    bool m_mountFailed = false;
    QString m_failMessage;
    Result m_result;
};
