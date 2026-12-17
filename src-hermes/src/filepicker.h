#pragma once

#include <QWidget>
#include <QLineEdit>
#include <QListWidget>
#include <QLabel>

// A file-system picker overlay, opened by typing "/" at a NON-first position in
// the composer (mirroring the Hermes CLI). It browses files/directories under a
// root directory: type to filter the current folder's entries. Enter INSERTS the
// highlighted entry — a file as-is, or a directory with a trailing "/" (so you can
// reference a folder like /tmp in your message, matching the CLI's path completion).
// Double-click a folder to BROWSE into it; ".." climbs to the parent. Esc closes.
// The chosen path is inserted back into the composer by the owner (MainWindow) at
// the cursor position recorded when "/" was typed.
//
// Remote-aware: when a remote Hermes host is active the owner mounts the remote
// workspace over sshfs and calls setRemoteMapping(), so the picker browses that
// local mount point but displays and inserts REMOTE paths (clamped at the mount
// root), never local disk paths by accident. showUnavailable() explains a
// failed/unavailable remote mount instead of silently scanning the local disk.
class FilePicker : public QWidget {
    Q_OBJECT

public:
    explicit FilePicker(QWidget *parent = nullptr);

    // Show the picker rooted at `root` (an absolute path on this machine, or
    // the local sshfs mount point when a remote mapping is set).
    void open(const QString &root);
    void closeOverlay();

    // Remote-aware mapping: browse localMountRoot but show/emit paths under
    // remoteRoot (e.g. remoteRoot="/srv/app", localMountRoot=<AppData>/mounts/…).
    void setRemoteMapping(const QString &remoteRoot, const QString &localMountRoot);
    void clearRemoteMapping();
    bool hasRemoteMapping() const { return !m_remoteRoot.isEmpty(); }
    // Remote browse could not be prepared (sshfs missing/failed): show the
    // reason and an empty list instead of the local filesystem.
    void showUnavailable(const QString &remoteRoot, const QString &message);

    // Test seams.
    QLineEdit *filterEdit() const { return m_filter; }
    QListWidget *listWidget() const { return m_list; }
    QLabel *pathLabel() const { return m_pathLabel; }
    QString pathLabelText() const;
    QString currentDisplayPath() const;

signals:
    void pathSelected(const QString &absolutePath);

public slots:
    void onFilterTextChanged(const QString &text);
    void onRunHighlighted();

private:
    void setupUI();
    void refreshList();
    void navigateTo(const QString &dir);
    void selectItem(QListWidgetItem *item);
    QString remoteForLocal(const QString &local) const;

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;

    QWidget *m_overlay = nullptr;
    QLineEdit *m_filter = nullptr;
    QListWidget *m_list = nullptr;
    QLabel *m_pathLabel = nullptr;
    QString m_root;     // the directory we were opened at
    QString m_current;  // the folder currently being browsed (local path)
    QString m_remoteRoot;      // remote root represented by m_localRoot
    QString m_localRoot;       // local mount root (clamp boundary)
    QString m_unavailableMessage;
};
