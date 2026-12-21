#include "remotemount.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>

namespace {
QString g_mountsFile;   // "" = /proc/mounts
QString g_mountBase;    // "" = <AppDataLocation>/mounts
int g_mountTimeoutMs = 15000;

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
    if (!f.open(QIODevice::ReadOnly)) {
        // macOS (and any non-procfs Unix) has no /proc/mounts: parse the BSD
        // `mount` table ("<source> on <target> (<fstype>, ...)").
        if (file == QLatin1String("/proc/mounts")) {
            const QString mountExe = QStandardPaths::findExecutable(QStringLiteral("mount"));
            if (!mountExe.isEmpty()) {
                QProcess p;
                p.start(mountExe, QStringList());
                if (p.waitForStarted(2000) && p.waitForFinished(5000)) {
                    static const QRegularExpression re(QStringLiteral("^(.*?) on (.+?) [(]([^,)]+)"));
                    const QString out = QString::fromUtf8(p.readAllStandardOutput());
                    for (const QString &line : out.split(QLatin1Char('\n'))) {
                        const auto m = re.match(line.trimmed());
                        if (m.hasMatch())
                            rows.append(MountRow{m.captured(1), m.captured(2), m.captured(3).trimmed()});
                    }
                }
            }
        }
        return rows;
    }
    // /proc/mounts reports st_size == 0 and Qt's atEnd() is already true before
    // the first read on such procfs files, so size/atEnd guarded readLine loops
    // see zero rows. readAll() reads until EOF regardless of the reported size;
    // split the bytes into lines ourselves (also works on pipes/FIFOs).
    const QByteArray data = f.readAll();
    for (const QByteArray &raw : data.split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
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
                     QStringLiteral("ConnectTimeout=10"),
                     QStringLiteral("reconnect"),
                     QStringLiteral("ServerAliveInterval=15"),
                     QStringLiteral("ServerAliveCountMax=3"),
                     QStringLiteral("StrictHostKeyChecking=accept-new"),
                     QStringLiteral("follow_symlinks")};
    opts += sshOptions;
    // No -f: sshfs daemonizes after a successful mount and the launcher exits,
    // so we verify the mount table without owning/killing a foreground FUSE
    // daemon (killing that leaves a "Transport endpoint is not connected" mount).
    QStringList argv{QStringLiteral("-o"), opts.join(QLatin1Char(','))};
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
    const int timeoutMs = g_mountTimeoutMs > 0 ? g_mountTimeoutMs : 15000;
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        const QString out = QString::fromUtf8(p.readAll()).trimmed();
        // A killed/hung sshfs may have established the FUSE mount before it had
        // to go away. Unmount it so no stale transport-endpoint mount remains.
        if (isMounted(point)) {
            QString ignored;
            unmount(point, &ignored);
        }
        result.error = out.isEmpty()
                           ? QObject::tr("sshfs timed out after %1 s and %2 is not usable as a remote workspace.")
                                 .arg(timeoutMs / 1000.0, 0, 'f', 1)
                                 .arg(point)
                           : out;
        return result;
    }
    const QString out = QString::fromUtf8(p.readAll()).trimmed();
    if (isMountedFor(destination, remotePath)) {
        result.ok = true;
        result.localPath = point;
        return result;
    }
    // Failed, or sshfs exited "successfully" without mounting. Never leave a
    // stale/wrong FUSE entry behind at our mount point (e.g. a hung sshfs).
    if (isMounted(point)) {
        QString ignored;
        unmount(point, &ignored);
    }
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
    const auto run = [&](const QString &flag) {
        QProcess p;
        p.start(tool, {flag, mountPoint});
        return p.waitForFinished(10000) && p.exitCode() == 0;
    };
    run(QStringLiteral("-u"));
    if (isMounted(mountPoint)) {
        // A dead/half-dead FUSE daemon (transport endpoint not connected) often
        // rejects a normal unmount; lazy unmount removes the mount entry anyway.
        run(QStringLiteral("-uz"));
    }
    // The mount table can update just after fusermount exits; poll briefly.
    for (int i = 0; i < 20 && isMounted(mountPoint); ++i) QThread::msleep(100);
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
void RemoteMount::setMountTimeoutMsForTests(int ms) { g_mountTimeoutMs = ms; }
QString RemoteMount::mountsFileForTests() { return g_mountsFile; }
