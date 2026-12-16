#include "remotemount.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>

namespace {
QString g_mountsFile;   // "" = /proc/mounts
QString g_mountBase;    // "" = <AppDataLocation>/mounts

QString decodeMountPath(const QString &escaped) {
    // /proc/mounts escapes space, tab, newline and backslash as \040 etc.
    QString out;
    for (int i = 0; i < escaped.size(); ++i) {
        if (escaped.at(i) == QLatin1Char('\\') && i + 3 < escaped.size()
            && escaped.at(i + 1).isDigit()) {
            bool ok = false;
            const int code = escaped.mid(i + 1, 3).toInt(&ok, 8);
            if (ok) {
                out += QLatin1Char(char(code));
                i += 3;
                continue;
            }
        }
        out += escaped.at(i);
    }
    return out;
}

QString cleanRemote(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return QStringLiteral("/");
    const QString cleaned = QDir::cleanPath(trimmed);
    return cleaned.isEmpty() ? QStringLiteral("/") : cleaned;
}

QString activeMountsFile() {
    return g_mountsFile.isEmpty() ? QStringLiteral("/proc/mounts") : g_mountsFile;
}

struct MountRow { QString source, target, fstype; };
QList<MountRow> readMountRows(const QString &file) {
    QList<MountRow> rows;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return rows;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.isEmpty()) continue;
        const QStringList fields = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 3) continue;
        rows.append(MountRow{decodeMountPath(fields.at(0)), decodeMountPath(fields.at(1)), fields.at(2)});
    }
    return rows;
}
}  // namespace

QStringList RemoteMount::sshfsArgv(const QString &destination, const QStringList &sshOptions,
                                   const QString &remotePath, const QString &mountPoint) {
    QStringList opts{QStringLiteral("BatchMode=yes"),
                     QStringLiteral("reconnect"),
                     QStringLiteral("ServerAliveInterval=15"),
                     QStringLiteral("ServerAliveCountMax=3"),
                     QStringLiteral("StrictHostKeyChecking=accept-new"),
                     QStringLiteral("follow_symlinks")};
    opts += sshOptions;
    QStringList argv{QStringLiteral("-f"), QStringLiteral("-o"), opts.join(QLatin1Char(','))};
    argv << QStringLiteral("%1:%2").arg(destination, cleanRemote(remotePath))
         << mountPoint;
    return argv;
}

QString RemoteMount::mountBase() {
    return g_mountBase.isEmpty()
               ? QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                     .filePath(QStringLiteral("mounts"))
               : g_mountBase;
}

QString RemoteMount::mountPointFor(const QString &destination, const QString &remotePath) {
    // Both the destination and the remote path are part of the key: changing
    // the workspace on the same host gets its own verified mount point.
    const QString key = destination.trimmed() + QLatin1Char('\n') + cleanRemote(remotePath);
    const QString id = QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
    return QDir(mountBase()).filePath(id);
}

bool RemoteMount::isMounted(const QString &path, const QString &mountsFile) {
    if (path.trimmed().isEmpty()) return false;
    const QString file = mountsFile.isEmpty() ? activeMountsFile() : mountsFile;
    const QString wanted = QFileInfo(path).canonicalFilePath().isEmpty()
                               ? QDir::cleanPath(path)
                               : QFileInfo(path).canonicalFilePath();
    for (const MountRow &row : readMountRows(file)) {
        const QString target = row.target;
        const QString canonical = QFileInfo(target).canonicalFilePath();
        if (target == path || target == wanted || canonical == wanted) return true;
    }
    return false;
}

bool RemoteMount::isMountedFor(const QString &destination, const QString &remotePath,
                               const QString &mountsFile) {
    const QString point = mountPointFor(destination, remotePath);
    if (!isMounted(point, mountsFile)) return false;
    const QString file = mountsFile.isEmpty() ? activeMountsFile() : mountsFile;
    const QString wanted = QFileInfo(point).canonicalFilePath().isEmpty()
                               ? QDir::cleanPath(point)
                               : QFileInfo(point).canonicalFilePath();
    const QString expected = destination.trimmed() + QStringLiteral(":") + cleanRemote(remotePath);
    const QString destPrefix = destination.trimmed() + QStringLiteral(":");
    for (const MountRow &row : readMountRows(file)) {
        const QString canonical = QFileInfo(row.target).canonicalFilePath();
        if (row.target == point || row.target == wanted || canonical == wanted) {
            if (row.source == expected || row.source.startsWith(destPrefix)) return true;
        }
    }
    return false;
}

MountResult RemoteMount::mount(const QString &destination, const QStringList &sshOptions,
                               const QString &remotePath) {
    MountResult result;
    if (destination.trimmed().isEmpty()) {
        result.error = QObject::tr("No SSH destination for the remote workspace.");
        return result;
    }
    const QString sshfs = QStandardPaths::findExecutable(QStringLiteral("sshfs"));
    if (sshfs.isEmpty()) {
        result.error = QObject::tr("sshfs isn't installed, so the remote workspace can't be shown here. "
                                   "Files stay available through the agent; install sshfs (user space, no root) "
                                   "to browse them locally.");
        return result;
    }
    const QString point = mountPointFor(destination, remotePath);
    // Already mounted from the exact same destination+path: reuse the verified
    // mount. A mount at this key from somewhere else is stale and replaced.
    if (isMounted(point)) {
        if (isMountedFor(destination, remotePath)) {
            result.ok = true;
            result.localPath = point;
            return result;
        }
        QString ignored;
        unmount(point, &ignored);
    }
    QDir().mkpath(point);
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(sshfs, sshfsArgv(destination, sshOptions, remotePath, point));
    if (!p.waitForStarted(10000)) {
        result.error = QObject::tr("Couldn't start sshfs: %1").arg(p.errorString());
        return result;
    }
    // sshfs stays in the foreground with -f; it is ready once the mount exists.
    auto verify = [&]() {
        if (!isMounted(point)) return false;
        result.ok = true;
        result.localPath = point;
        return true;
    };
    for (int i = 0; i < 40; ++i) {
        if (verify()) {
            p.kill();   // detached mount survives; we only wanted it established
            p.waitForFinished(1000);
            return result;
        }
        if (p.waitForFinished(500)) {
            // The child may have mounted and exited between the check above
            // and waitForFinished; check once more before treating it as failed.
            if (verify()) return result;
            break;   // exited without mounting: failed
        }
        QThread::msleep(500);
    }
    p.kill();
    p.waitForFinished(1000);
    const QString out = QString::fromUtf8(p.readAll()).trimmed();
    result.error = out.isEmpty()
                       ? QObject::tr("sshfs reported no error but %1 is not a mount. The pane will not show a "
                                     "plain folder as if it were the remote workspace.").arg(point)
                       : out;
    return result;
}

bool RemoteMount::unmount(const QString &mountPoint, QString *error) {
    if (!isMounted(mountPoint)) return true;
    const QString fusermount = QStandardPaths::findExecutable(QStringLiteral("fusermount3"));
    const QString tool = fusermount.isEmpty()
                             ? QStandardPaths::findExecutable(QStringLiteral("fusermount"))
                             : fusermount;
    if (tool.isEmpty()) {
        if (error) *error = QObject::tr("fusermount isn't available to unmount %1.").arg(mountPoint);
        return false;
    }
    QProcess p;
    p.start(tool, {QStringLiteral("-u"), mountPoint});
    if (!p.waitForFinished(10000) || p.exitCode() != 0) {
        p.start(tool, {QStringLiteral("-uz"), mountPoint});   // lazy fallback
        p.waitForFinished(10000);
    }
    if (isMounted(mountPoint)) {
        if (error) *error = QObject::tr("%1 is still mounted.").arg(mountPoint);
        return false;
    }
    return true;
}

bool RemoteMount::sshfsAvailable() {
    return !QStandardPaths::findExecutable(QStringLiteral("sshfs")).isEmpty();
}

QString RemoteMount::sshfsMissingHint() {
    return QObject::tr("sshfs isn't installed — remote folders can't be mounted or browsed here. "
                       "Install sshfs (user space, no root) to browse remote locations and use "
                       "remote workspaces from this machine.");
}

QStringList RemoteMount::ownedMountPoints(const QString &mountsFile) {
    QStringList out;
    const QString base = QDir::cleanPath(mountBase());
    const QString file = mountsFile.isEmpty() ? activeMountsFile() : mountsFile;
    for (const MountRow &row : readMountRows(file)) {
        const QString target = QDir::cleanPath(row.target);
        if (target == base || target.startsWith(base + QLatin1Char('/'))) {
            if (!out.contains(row.target)) out << row.target;
        }
    }
    return out;
}

bool RemoteMount::cleanupOwned(QString *error) {
    bool ok = true;
    for (const QString &point : ownedMountPoints()) {
        QString err;
        if (!unmount(point, &err)) {
            ok = false;
            if (error) *error = err;
        }
    }
    return ok;
}

void RemoteMount::setMountsFileForTests(const QString &path) { g_mountsFile = path; }
void RemoteMount::setMountBaseForTests(const QString &path) { g_mountBase = path; }
QString RemoteMount::mountsFileForTests() { return g_mountsFile; }
