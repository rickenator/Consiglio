#pragma once

#include <QAbstractListModel>
#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

// One row in a directory listing.
struct FileEntry {
    QString name;
    QString path;
    bool isDir = false;
    bool isHidden = false;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    QString kind;   // "folder", "image", "text", "binary", "other"
};

// A directory listing that does not rely on inotify.
//
// inotify reports what THIS machine did. A file written by another host on an
// sshfs/NFS mount produces no event at all, so an event-driven view goes stale
// and stays stale. This scanner stats the directory on a timer, builds a
// signature of (name, size, mtime, mode) and republishes only when the
// signature changes — no flicker, no idle churn, and it behaves the same on a
// mount as on a local disk. (Same reasoning as FileBoss's poller.)
class DirectoryScanner : public QObject {
    Q_OBJECT
public:
    explicit DirectoryScanner(QObject *parent = nullptr);

    void setRoot(const QString &path);
    QString root() const { return m_root; }
    void setShowHidden(bool hidden);
    bool showHidden() const { return m_hidden; }

    void refreshNow();           // poll immediately (after an explicit action)
    QList<FileEntry> entries() const { return m_entries; }
    QString error() const { return m_error; }

    static QString kindOf(const QString &name, bool isDir);

signals:
    // The listing changed (new files appeared, sizes moved, a rename landed).
    void changed();

private:
    void poll();
    void scan();

    QString m_root;
    bool m_hidden = false;
    QList<FileEntry> m_entries;
    QByteArray m_signature;
    QString m_error;
    QTimer m_timer;
};

// The list model over a scanner: directories first, then files, each
// case-insensitively alphabetical.
class FileListModel : public QAbstractListModel {
    Q_OBJECT
public:
    explicit FileListModel(DirectoryScanner *scanner, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    FileEntry entryAt(int row) const;

    enum Roles { NameRole = Qt::UserRole + 1, PathRole, IsDirRole, SizeRole, KindRole, HiddenRole };

private:
    DirectoryScanner *m_scanner;
};
