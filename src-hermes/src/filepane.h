#pragma once

#include <QModelIndex>
#include <QWidget>

namespace ui { class ElidedLabel; }

class DirectoryScanner;
class FileListModel;
class QLabel;
class QLineEdit;
class QListView;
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
class FilePane : public QWidget {
    Q_OBJECT
public:
    explicit FilePane(QWidget *parent = nullptr);

    void setRoot(const QString &path);
    // Mount `destination:remotePath` and root the pane there. Refuses (and says
    // why) when the mount cannot be verified — a plain folder must never stand
    // in for the remote workspace.
    bool openRemote(const QString &destination, const QStringList &sshOptions, const QString &remotePath);
    void showMessage(const QString &text);
    QString root() const;
    void refresh();
    void focusFilter();

    // Test seams.
    DirectoryScanner *scanner() const { return m_scanner; }
    QListView *listView() const { return m_list; }
    QString previewText() const;

private slots:
    void onSelectionChanged(const QModelIndex &current, const QModelIndex &previous);
    void onActivated(const QModelIndex &index);
    void onFilterChanged(const QString &text);

private:
    void navigate(const QString &path);
    void goUp();
    void showPreview(const QString &path, const QString &kind);
    void clearPreview();
    bool isListed(const QString &path) const;
    void restyle();

    DirectoryScanner *m_scanner = nullptr;
    FileListModel *m_model = nullptr;
    QSortFilterProxyModel *m_proxy = nullptr;

    ui::ElidedLabel *m_pathLabel = nullptr;
    QLineEdit *m_filter = nullptr;
    QListView *m_list = nullptr;
    QPushButton *m_up = nullptr;
    QPushButton *m_hidden = nullptr;
    QPushButton *m_open = nullptr;
    QSplitter *m_split = nullptr;
    ui::ElidedLabel *m_previewTitle = nullptr;
    QLabel *m_previewImage = nullptr;
    QPlainTextEdit *m_previewText = nullptr;
    QString m_selectedPath;
};
