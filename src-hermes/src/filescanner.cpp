#include "filescanner.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include "theme.h"
#include <QFileInfo>

#include <algorithm>

namespace {
constexpr int kPollMs = 4000;
constexpr int kMaxEntries = 20000;   // a directory, not a filesystem

bool isImageName(const QString &n) {
    static const QStringList exts{"png", "jpg", "jpeg", "gif", "bmp", "webp", "svg", "ico"};
    return exts.contains(QFileInfo(n).suffix().toLower());
}
bool isTextName(const QString &n) {
    static const QStringList exts{"txt", "md", "markdown", "json", "yaml", "yml", "toml", "ini",
                                  "conf", "cfg", "log", "py", "c", "h", "cpp", "hpp", "cc", "rs",
                                  "go", "js", "ts", "tsx", "jsx", "css", "html", "sh", "bash",
                                  "zsh", "sql", "xml", "cmake", "gitignore", "env", "csv", "tsv"};
    const QString suffix = QFileInfo(n).suffix().toLower();
    return exts.contains(suffix) || n.startsWith(QLatin1Char('.'));
}
}  // namespace

QString DirectoryScanner::kindOf(const QString &name, bool isDir) {
    if (isDir) return QStringLiteral("folder");
    if (isImageName(name)) return QStringLiteral("image");
    if (isTextName(name)) return QStringLiteral("text");
    return QStringLiteral("binary");
}

DirectoryScanner::DirectoryScanner(QObject *parent) : QObject(parent) {
    m_timer.setInterval(kPollMs);
    connect(&m_timer, &QTimer::timeout, this, &DirectoryScanner::poll);
}

void DirectoryScanner::setRoot(const QString &path) {
    const QString cleaned = QDir::cleanPath(path);
    if (cleaned == m_root) {
        scan();
        return;
    }
    m_root = cleaned;
    m_entries.clear();
    m_signature.clear();
    m_error.clear();
    scan();
    if (m_root.isEmpty()) m_timer.stop();
    else m_timer.start();
    emit changed();
}

void DirectoryScanner::setShowHidden(bool hidden) {
    if (hidden == m_hidden) return;
    m_hidden = hidden;
    scan();
    emit changed();
}

void DirectoryScanner::refreshNow() { poll(); }

void DirectoryScanner::poll() {
    scan();
    if (QDir(m_root).exists()) m_timer.start();   // keep polling a mounted dir
}

void DirectoryScanner::scan() {
    QList<FileEntry> fresh;
    m_error.clear();
    if (m_root.isEmpty()) {
        m_entries.clear();
        m_signature.clear();
        return;
    }
    QDir dir(m_root);
    if (!dir.exists()) {
        m_error = QObject::tr("%1 doesn't exist (any more).").arg(m_root);
        m_entries.clear();
        m_signature.clear();
        return;
    }
    const QFileInfoList infos = dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot
                                                      | (m_hidden ? QDir::Hidden : QDir::NoFilter),
                                                  QDir::NoSort);
    if (infos.isEmpty() && !dir.isReadable()) {
        m_error = QObject::tr("Can't read %1.").arg(m_root);
    }
    fresh.reserve(qMin(infos.size(), kMaxEntries));
    for (const QFileInfo &info : infos) {
        if (fresh.size() >= kMaxEntries) break;
        // Belt and braces: QDir's NoDotAndDotDot is not reliable when other
        // filter bits are combined, and a listing must never offer "." or "..".
        if (info.fileName() == QLatin1String(".") || info.fileName() == QLatin1String("..")) continue;
        // On Windows QDir/QFileInfo only honour the hidden attribute, so a
        // dotfile like ".git" would slip through. Treat a leading dot as
        // hidden on every platform.
        const bool hidden = info.isHidden() || info.fileName().startsWith(QLatin1Char('.'));
        if (hidden && !m_hidden) continue;
        FileEntry e;
        e.name = info.fileName();
        e.path = info.absoluteFilePath();
        e.isDir = info.isDir();
        e.isHidden = hidden;
        e.size = e.isDir ? 0 : info.size();
        e.mtimeMs = info.lastModified().toMSecsSinceEpoch();
        e.kind = kindOf(e.name, e.isDir);
        fresh.append(e);
    }
    std::sort(fresh.begin(), fresh.end(), [](const FileEntry &a, const FileEntry &b) {
        if (a.isDir != b.isDir) return a.isDir;   // folders first
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    // Signature: only what the view shows. A change in any of it — including a
    // same-size rewrite within the same second — is a republish.
    QCryptographicHash hash(QCryptographicHash::Sha1);
    for (const FileEntry &e : fresh) {
        hash.addData(e.name.toUtf8());
        hash.addData(e.kind.toUtf8());
        hash.addData(QByteArray::number(e.size));
        hash.addData(QByteArray::number(e.mtimeMs));
    }
    const QByteArray signature = hash.result();
    if (signature == m_signature) return;   // nothing to say
    m_signature = signature;
    m_entries = fresh;
    emit changed();
}

// ─── Model ────────────────────────────────────────────────────────────────

FileListModel::FileListModel(DirectoryScanner *scanner, QObject *parent)
    : QAbstractListModel(parent), m_scanner(scanner) {
    connect(scanner, &DirectoryScanner::changed, this, [this]() {
        beginResetModel();
        endResetModel();
    });
}

int FileListModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_scanner->entries().size();
}

FileEntry FileListModel::entryAt(int row) const {
    const auto entries = m_scanner->entries();
    return row >= 0 && row < entries.size() ? entries.at(row) : FileEntry();
}

QVariant FileListModel::data(const QModelIndex &index, int role) const {
    const FileEntry e = entryAt(index.row());
    if (e.name.isEmpty() && role != Qt::DisplayRole) return QVariant();
    switch (role) {
    case Qt::DisplayRole: return e.isDir ? e.name + QLatin1Char('/') : e.name;
    case Qt::DecorationRole: {
        const Theme &t = Theme::instance();
        return e.isDir ? t.icon(QStringLiteral("folder"), t.tokens().accent)
                       : t.icon(e.kind == QLatin1String("image") ? QStringLiteral("image") : QStringLiteral("file-text"));
    }
    case Qt::ToolTipRole: return e.path;
    case NameRole: return e.name;
    case PathRole: return e.path;
    case IsDirRole: return e.isDir;
    case SizeRole: return e.size;
    case KindRole: return e.kind;
    case HiddenRole: return e.isHidden;
    default: return QVariant();
    }
}

QHash<int, QByteArray> FileListModel::roleNames() const {
    return {{NameRole, "name"},   {PathRole, "path"}, {IsDirRole, "isDir"},
            {SizeRole, "size"},   {KindRole, "kind"}, {HiddenRole, "hidden"}};
}
