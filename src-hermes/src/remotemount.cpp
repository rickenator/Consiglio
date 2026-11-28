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
    argv << QStringLiteral("%1:%2").arg(destination, remotePath.isEmpty() ? QStringLiteral("/")
                                                                        : remotePath)
         << mountPoint;
    return argv;
}

QString RemoteMount::mountPointFor(const QString &destination) {
    const QString base = g_mountBase.isEmpty()
                             ? QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                   .filePath(QStringLiteral("mounts"))
                             : g_mountBase;
    const QString id = QString::fromLatin1(
        QCryptographicHash::hash(destination.toUtf8(), QCryptographicHash::Sha1).toHex().left(12));
    return QDir(base).filePath(id);
}

bool RemoteMount::isMounted(const QString &path, const QString &mountsFile) {
    if (path.trimmed().isEmpty()) return false;
    const QString file = mountsFile.isEmpty()
                             ? (g_mountsFile.isEmpty() ? QStringLiteral("/proc/mounts") : g_mountsFile)
                             : mountsFile;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QString wanted = QFileInfo(path).canonicalFilePath().isEmpty()
                               ? QDir::cleanPath(path)
                               : QFileInfo(path).canonicalFilePath();
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.isEmpty()) continue;
        const QStringList fields = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 2) continue;
        const QString target = decodeMountPath(fields.at(1));
        const QString canonical = QFileInfo(target).canonicalFilePath();
        if (target == path || target == wanted || canonical == wanted) return true;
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
    const QString point = mountPointFor(destination);
    if (isMounted(point)) {
        result.ok = true;
        result.localPath = point;
        return result;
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
    for (int i = 0; i < 40; ++i) {
        if (isMounted(point)) {
            p.kill();   // detached mount survives; we only wanted it established
            p.waitForFinished(1000);
            result.ok = true;
            result.localPath = point;
            return result;
        }
        if (p.waitForFinished(500)) break;   // exited: failed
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

void RemoteMount::setMountsFileForTests(const QString &path) { g_mountsFile = path; }
void RemoteMount::setMountBaseForTests(const QString &path) { g_mountBase = path; }
