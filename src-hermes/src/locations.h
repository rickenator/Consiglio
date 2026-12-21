#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

#include "hostmanager.h"

class QObject;

// One entry in the unified filesystem locations model. The model is
// independent of the active Hermes host: it describes what the Files pane
// sidebar and the workspace picker can browse — local places and volumes,
// Hermes hosts (affinity-tagged), SSH-config hosts, fstab shares and existing
// sshfs mounts, and persisted server bookmarks.
struct Location {
    QString id;          // stable-ish identifier
    QString kind;        // place, device, hermes, ssh, fstab, mount, bookmark, connect
    QString label;
    QString detail;      // tooltip detail
    QString badge;       // source / affinity badge ("This machine", "Local Hermes", "<host> Hermes", "SSH", …)
    QString path;        // local path, or remote path for remote locations
    QString destination; // ssh destination (remote locations / Hermes profiles)
    QString hostId;      // HostManager profile id for hermes entries
    QString options;     // ssh options line (Hermes profiles / bookmarks)
    QString localPath;   // local mount target when the location is already mounted
    bool remote = false;
    bool mounted = false;
    bool active = false; // active Hermes host / affinity
    bool local = false;

    bool isRemote() const { return remote; }
};

// The affinity rule: what a (Hermes host, workspace location) pair means and
// what path the session should use.
struct WorkspacePlan {
    enum Status { Native, MountRemote, Incompatible };
    Status status = Incompatible;
    QString workspacePath;   // session workspace path
    QString destination;     // ssh destination (MountRemote / remote native)
    QString remotePath;      // remote path (MountRemote / remote native)
    QString message;         // explanation / hint
    bool switchToLocalOffered = false;
};

// Discovery of filesystem locations. No network probing: only files that are
// already on this machine (~/.ssh/config, /etc/fstab, /proc/mounts) and the
// configured HostManager profiles + saved bookmarks.
class Locations {
public:
    enum Role {
        KindRole = Qt::UserRole + 1,
        PathRole,
        DestinationRole,
        HostIdRole,
        BadgeRole,
        RemoteRole,
        MountedRole,
        ActiveRole,
        LocationIdRole,
        DetailRole,
        OptionsRole,
        LocalPathRole,
    };

    // All discovered locations ordered affinity-first: This Machine local
    // places/devices, active Hermes host first + other Hermes profiles,
    // SSH-config aliases, fstab shares / existing sshfs mounts, bookmarks,
    // and a "Connect to server…" entry.
    static QList<Location> discover(const QString &activeHostId = QString());

    static QList<Location> localPlaces();
    static QList<Location> localDevices();
    static QList<Location> hermesHosts(const QString &activeHostId = QString());
    static QList<Location> sshConfigHosts();
    static QList<Location> sharesAndMounts();
    static QList<Location> sshfsMounts();
    static QList<Location> bookmarks();
    static Location connectLocation();

    // Fleet-global shared store. Every fleet host exposes the same user path
    // (~/fleet-share -> apex NFS export); any Hermes host can read it.
    // CONSIGLIO_FLEET_SHARE overrides the root (tests / non-fleet hosts).
    static QString fleetShareRoot();
    static bool fleetShareAvailable();
    static Location fleetShareLocation();
    // Copy `localDir` into <root>/consiglio-shares/<hostName>/<basename> and
    // return that shared path (same string on every fleet host). The source
    // directory is copied; this is a snapshot, not a live mirror.
    static QString stageToFleetShare(const QString &localDir, const QString &hostName,
                                     QString *error = nullptr);

    // Optional explicit LAN scan: TCP-connect to each host/port and keep the
    // ones that send an SSH banner ("SSH-..."). Returns endpoints as "host"
    // for port 22 or "host:port" otherwise. No credentials, no login attempt;
    // sockets are children of `context`, so destroying it cancels the scan.
    static void scanSshHosts(const QStringList &hosts, const QList<quint16> &ports,
                             QObject *context,
                             std::function<void(const QStringList &endpoints)> done,
                             int timeoutMs = 600);

    // Pure parsers (pin them in tests).
    static QStringList parseSshConfigHosts(const QString &text);
    struct FstabShare { QString source, target, fstype; bool network = false; };
    static QList<FstabShare> parseFstab(const QString &text);
    struct MountEntry { QString source, target, fstype, options; };
    static QList<MountEntry> parseMounts(const QString &text);

    // Persisted network bookmarks (QSettings "locations/bookmarks", JSON).
    struct Bookmark { QString name, destination, remotePath, options; };
    static QList<Bookmark> savedBookmarks();
    static bool addBookmark(const Bookmark &b);
    static bool removeBookmark(const QString &destination, const QString &remotePath);

    // Affinity rule for a workspace selection.
    static WorkspacePlan resolveWorkspace(const HostProfile &host,
                                          bool locationRemote,
                                          const QString &destination,
                                          const QString &path);
    static bool destinationMatches(const HostProfile &host, const QString &destination);

    // Test seams: point the discovery at fixture files ("" restores default).
    static void setTestFiles(const QString &sshConfig, const QString &fstab, const QString &mounts);
    static void resetTestFiles();
    static QString sshConfigFile();
    static QString fstabFile();
    static QString mountsFile();
};
