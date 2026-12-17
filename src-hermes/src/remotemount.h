#pragma once

#include <QString>
#include <QStringList>

// A remote workspace, mounted locally so the files panel can use ordinary paths.
//
// sshfs (user space, no root) of `<destination>:<remote path>` into a per-host
// directory, with the options FileBoss proved out for unreliable networks. The
// important part is not the mount but the CHECK: a directory that is not
// actually a mount looks exactly like an empty folder, and anything written
// into it would land on the local disk instead of the remote workspace. Every
// caller goes through isMounted() before trusting a path, and the pane refuses
// to show a root it could not verify.
struct MountResult {
    bool ok = false;
    QString localPath;   // mount point when ok
    QString error;
};

class RemoteMount {
public:
    // The argv for sshfs; pure, so tests can pin it.
    static QStringList sshfsArgv(const QString &destination, const QStringList &sshOptions,
                                 const QString &remotePath, const QString &mountPoint);
    // Mountpoint for a destination+remote path inside the app's data dir.
    // Keyed by BOTH the destination and the remote path, so changing the
    // remote workspace never reuses a stale mount for the same host.
    static QString mountPointFor(const QString &destination, const QString &remotePath = QString());
    static QString mountBase();

    // True only if /proc/mounts (or an injected file) has an entry whose
    // target is this path. Absence is what stops a local folder being used as
    // if it were remote.
    static bool isMounted(const QString &path, const QString &mountsFile = QString());
    // True only when the mount table proves `point` is mounted from
    // `destination` (source matches destination:*).
    static bool isMountedFor(const QString &destination, const QString &remotePath,
                             const QString &mountsFile = QString());

    static MountResult mount(const QString &destination, const QStringList &sshOptions,
                             const QString &remotePath);
    static bool unmount(const QString &mountPoint, QString *error);

    // Earlier detection than the first mount attempt: sshfs availability and a
    // clear hint shown in Connection / the Files pane.
    static bool sshfsAvailable();
    static QString sshfsMissingHint();
    // Mount points we own under the app-data mount dir that are currently in
    // the mount table. Used for lazy cleanup on host switch / app exit.
    static QStringList ownedMountPoints(const QString &mountsFile = QString());
    static bool cleanupOwned(QString *error = nullptr);

    // Tests point these at fixtures / a temp dir.
    static void setMountsFileForTests(const QString &path);
    static void setMountBaseForTests(const QString &path);
    static void setMountTimeoutMsForTests(int ms);
    static QString mountsFileForTests();
};
