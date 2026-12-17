#pragma once

#include <QModelIndex>
#include <QWidget>

#include "locations.h"

namespace ui { class ElidedLabel; }

class DirectoryScanner;
class FileListModel;
class QLabel;
class QLineEdit;
class QListView;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QSortFilterProxyModel;
class QSplitter;

// The workspace files, read-only, in a panel beside the conversation.
//
// Read-only is a decision, not a limitation: the agent is the thing allowed to
// change files (it has the approvals), and a browser that can delete over a
// network mount with no undo earns its keep only after it has earned trust.
// What this panel is for: see what is there, look inside a file, read an image,
// and hand a path to the editor of your choice.
//
// The listing comes from DirectoryScanner (poll + signature), so a file written
// by another host appears without an inotify event.
//
// A collapsible Locations sidebar (modeled on FileBoss) lists Places, Devices,
// Hosts (This machine + Hermes affinity first + discovered), Mounts & Shares
// and Bookmarks, with a Connect-to-server (sshfs) action.
class FilePane : public QWidget {
    Q_OBJECT
public:
    explicit FilePane(QWidget *parent = nullptr);
    ~FilePane() override;

    void setRoot(const QString &path);
    // Mount `destination:remotePath` and root the pane there. Refuses (and says
    // why) when the mount cannot be verified — a plain folder must never stand
    // in for the remote workspace. Changing the remote path remounts (the old
    // mount is unmounted); navigation is clamped at the mount root.
    bool openRemote(const QString &destination, const QStringList &sshOptions, const QString &remotePath,
                    const QString &optionsLine = QString());
    void showMessage(const QString &text);
    QString root() const;
    void refresh();
    void focusFilter();

    // Remote lifecycle.
    QString mountedPoint() const { return m_mountedPoint; }
    QString remoteDestination() const { return m_remoteDest; }
    QString remotePath() const { return m_remotePath; }
    QString clampRoot() const { return m_clampRoot; }
    QWidget *locationsSidebar() const;
    void refreshLocations();
    // Unmount the mount this pane opened (used on host switch / app exit).
    void releaseRemote();
    // When the active Hermes workspace is known, clicking that host in the
    // sidebar opens the workspace path instead of the remote root.
    void setRemoteWorkspaceHint(const QString &destination, const QString &path);
    bool sidebarPreferredVisible() const { return m_sidebarPreferred; }
    void setSidebarPreferredVisible(bool visible);
    void toggleSidebar();
    void openConnectDialog();
    void openLocationById(const QString &locationId);
    // Build the sidebar item context menu (caller owns the menu). Exposed for
    // tests so actions can be inspected and triggered without exec().
    QMenu *createSidebarContextMenu(QListWidgetItem *item);

    // Test seams.
    DirectoryScanner *scanner() const { return m_scanner; }
    QListView *listView() const { return m_list; }
    QListWidget *sidebarList() const { return m_sidebar; }
    QString previewText() const;
    QString lastError() const { return m_lastError; }

protected:
    void resizeEvent(QResizeEvent *event) override;

private slots:
    void onSelectionChanged(const QModelIndex &current, const QModelIndex &previous);
    void onActivated(const QModelIndex &index);
    void onFilterChanged(const QString &text);
    void onSidebarItemClicked(class QListWidgetItem *item);
    void onSidebarContextMenu(const QPoint &pos);

private:
    void navigate(const QString &path);
    void goUp();
    void showPreview(const QString &path, const QString &kind);
    void clearPreview();
    bool isListed(const QString &path) const;
    void restyle();
    void updateSidebarVisibility();
    void openLocation(const Location &loc);
    QString displayPathFor(const QString &localRoot) const;
    void showUnavailable(const QString &title, const QString &text);
    void unmountSidebarPoint(const QString &point);

    DirectoryScanner *m_scanner = nullptr;
    FileListModel *m_model = nullptr;
    QSortFilterProxyModel *m_proxy = nullptr;

    ui::ElidedLabel *m_pathLabel = nullptr;
    QLineEdit *m_filter = nullptr;
    QListView *m_list = nullptr;
    QPushButton *m_sidebarToggle = nullptr;
    QPushButton *m_up = nullptr;
    QPushButton *m_hidden = nullptr;
    QPushButton *m_open = nullptr;
    QSplitter *m_split = nullptr;
    QListWidget *m_sidebar = nullptr;
    ui::ElidedLabel *m_previewTitle = nullptr;
    QLabel *m_previewImage = nullptr;
    QPlainTextEdit *m_previewText = nullptr;
    QString m_selectedPath;

    // Remote mount tracking.
    QString m_mountedPoint;
    QString m_remoteDest;
    QString m_remotePath;
    QString m_clampRoot;
    QString m_remoteOptions;
    QString m_workspaceHintDest;
    QString m_workspaceHintPath;
    QString m_lastError;

    bool m_sidebarPreferred = true;
    bool m_sidebarForced = false;
};
