#include "locations.h"

#include "remotemount.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <memory>

namespace {
QString g_sshConfig;
QString g_fstab;
QString g_mounts;

const char *kBookmarksKey = "locations/bookmarks";

bool isPseudoFs(const QString &fstype) {
    static const QStringList pseudo{
        QStringLiteral("proc"), QStringLiteral("sysfs"), QStringLiteral("devtmpfs"),
        QStringLiteral("devpts"), QStringLiteral("tmpfs"), QStringLiteral("cgroup"),
        QStringLiteral("cgroup2"), QStringLiteral("pstore"), QStringLiteral("bpf"),
        QStringLiteral("debugfs"), QStringLiteral("tracefs"), QStringLiteral("securityfs"),
        QStringLiteral("fusectl"), QStringLiteral("configfs"), QStringLiteral("efivarfs"),
        QStringLiteral("mqueue"), QStringLiteral("hugetlbfs"), QStringLiteral("ramfs"),
        QStringLiteral("autofs"), QStringLiteral("binfmt_misc"), QStringLiteral("rpc_pipefs"),
        QStringLiteral("nsfs"), QStringLiteral("squashfs"), QStringLiteral("overlay"),
        QStringLiteral("fuse.gvfsd-fuse"), QStringLiteral("fuse.portal"),
        QStringLiteral("none"), QStringLiteral("run"), QStringLiteral("rootfs")};
    return pseudo.contains(fstype);
}

bool isNetworkFs(const QString &fstype) {
    return fstype.startsWith(QLatin1String("nfs"))
           || fstype.startsWith(QLatin1String("cifs"))
           || fstype.startsWith(QLatin1String("smb"))
           || fstype.startsWith(QLatin1String("fuse.sshfs"))
           || fstype == QLatin1String("sshfs")
           || fstype.startsWith(QLatin1String("fuse.rclone"))
           || fstype.startsWith(QLatin1String("fuse.smbnetfs"));
}

QString readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString defaultSshConfig() {
    return QDir::home().filePath(QStringLiteral(".ssh/config"));
}

QStringList mountsEntries(const QString &mountsFile = QString());
}  // namespace

// ─── Parsers ──────────────────────────────────────────────────────────────

QStringList Locations::parseSshConfigHosts(const QString &text) {
    QStringList out;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        // "Host alias1 alias2" (HostName / Match / other keywords ignored).
        const QString lower = line.toLower();
        if (!lower.startsWith(QLatin1String("host")) || lower.size() <= 4) continue;
        const QChar sep = line.at(4);
        if (!sep.isSpace() && sep != QLatin1Char('=')) continue;
        const QString rest = line.mid(5).trimmed();
        for (const QString &tok : rest.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts)) {
            if (tok.contains(QLatin1Char('*')) || tok.contains(QLatin1Char('?'))
                || tok.contains(QLatin1Char('!')))
                continue;   // wildcard / negated blocks are not addressable hosts
            if (tok.startsWith(QLatin1Char('#'))) break;
            if (tok.isEmpty()) continue;
            if (!out.contains(tok)) out << tok;
        }
    }
    return out;
}

QList<Locations::FstabShare> Locations::parseFstab(const QString &text) {
    QList<FstabShare> out;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        const QStringList parts = line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (parts.size() < 3) continue;
        const QString &src = parts.at(0);
        const QString &tgt = parts.at(1);
        const QString &fstype = parts.at(2);
        const bool net = isNetworkFs(fstype);
        if (!net) continue;
        out.append(FstabShare{src, tgt, fstype, true});
    }
    return out;
}

QList<Locations::MountEntry> Locations::parseMounts(const QString &text) {
    QList<MountEntry> out;
    for (const QString &raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty()) continue;
        const QStringList fields = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 3) continue;
        MountEntry e;
        e.source = fields.at(0);
        e.target = fields.at(1);
        e.fstype = fields.at(2);
        e.options = fields.size() > 3 ? fields.at(3) : QString();
        // Decode \040-style octal escapes in source and target.
        auto decode = [](const QString &s) {
            QString r;
            for (int i = 0; i < s.size(); ++i) {
                if (s.at(i) == QLatin1Char('\\') && i + 3 < s.size() && s.at(i + 1).isDigit()) {
                    bool ok = false;
                    const int code = s.mid(i + 1, 3).toInt(&ok, 8);
                    if (ok) { r += QLatin1Char(char(code)); i += 3; continue; }
                }
                r += s.at(i);
            }
            return r;
        };
        e.source = decode(e.source);
        e.target = decode(e.target);
        out.append(e);
    }
    return out;
}

// ─── Test seams ───────────────────────────────────────────────────────────

void Locations::setTestFiles(const QString &sshConfig, const QString &fstab, const QString &mounts) {
    g_sshConfig = sshConfig;
    g_fstab = fstab;
    g_mounts = mounts;
}
void Locations::resetTestFiles() { g_sshConfig.clear(); g_fstab.clear(); g_mounts.clear(); }
QString Locations::sshConfigFile() { return g_sshConfig.isEmpty() ? defaultSshConfig() : g_sshConfig; }
QString Locations::fstabFile() { return g_fstab.isEmpty() ? QStringLiteral("/etc/fstab") : g_fstab; }
QString Locations::mountsFile() {
    return g_mounts.isEmpty()
               ? (RemoteMount::mountsFileForTests().isEmpty() ? QStringLiteral("/proc/mounts")
                                                              : RemoteMount::mountsFileForTests())
               : g_mounts;
}

// ─── Sources ──────────────────────────────────────────────────────────────

QList<Location> Locations::localPlaces() {
    QList<Location> out;
    const QString home = QDir::homePath();
    const struct { const char *label; const char *rel; const char *icon; } places[] = {
        {"Home", "", "house"},
        {"Desktop", "Desktop", "monitor"},
        {"Documents", "Documents", "folder"},
        {"Downloads", "Downloads", "download"},
        {"Pictures", "Pictures", "folder"},
        {"Music", "Music", "folder"},
        {"Videos", "Videos", "folder"},
    };
    for (const auto &p : places) {
        const QString path = QString::fromLatin1(p.rel).isEmpty()
                                 ? home
                                 : QDir(home).filePath(QString::fromLatin1(p.rel));
        if (QString::fromLatin1(p.rel).isEmpty() || QDir(path).exists()) {
            Location loc;
            loc.id = QStringLiteral("place:") + QLatin1String(p.label);
            loc.kind = QStringLiteral("place");
            loc.label = QString::fromLatin1(p.label);
            loc.badge = QStringLiteral("This machine");
            loc.path = path;
            loc.local = true;
            loc.detail = path;
            out.append(loc);
        }
    }
    Location fs;
    fs.id = QStringLiteral("place:File System");
    fs.kind = QStringLiteral("place");
    fs.label = QStringLiteral("File System");
    fs.badge = QStringLiteral("This machine");
    fs.path = QStringLiteral("/");
    fs.local = true;
    fs.detail = QStringLiteral("/");
    out.append(fs);
    return out;
}

QList<Location> Locations::localDevices() {
    QList<Location> out;
    const auto entries = parseMounts(readAll(mountsFile()));
    QSet<QString> seen;
    for (const MountEntry &e : entries) {
        if (isPseudoFs(e.fstype) || isNetworkFs(e.fstype)) continue;
        if (e.target == QLatin1String("/")) continue;
        if (e.target.startsWith(QLatin1String("/proc")) || e.target.startsWith(QLatin1String("/sys"))
            || e.target.startsWith(QLatin1String("/dev")) || e.target.startsWith(QLatin1String("/run"))
            || e.target.startsWith(QLatin1String("/snap")) || e.target.startsWith(QLatin1String("/var/lib")))
            continue;
        if (e.source.startsWith(QLatin1String("/dev/")) && !e.target.startsWith(QLatin1String("/media"))
            && !e.target.startsWith(QLatin1String("/mnt")) && !e.target.startsWith(QLatin1String("/run/media")))
            continue;
        if (seen.contains(e.target)) continue;
        seen.insert(e.target);
        Location loc;
        loc.id = QStringLiteral("device:") + e.target;
        loc.kind = QStringLiteral("device");
        loc.label = QFileInfo(e.target).fileName().isEmpty() ? e.target : QFileInfo(e.target).fileName();
        loc.badge = QStringLiteral("This machine");
        loc.path = e.target;
        loc.local = true;
        loc.mounted = true;
        loc.detail = QStringLiteral("%1\n%2").arg(e.source, e.fstype);
        out.append(loc);
    }
    return out;
}

QList<Location> Locations::hermesHosts(const QString &activeHostId) {
    const QList<HostProfile> all = HostManager::profiles();
    const QString activeId = activeHostId.isEmpty() ? HostManager::activeId() : activeHostId;
    const auto mirrorEntries = parseMounts(readAll(mountsFile()));
    auto mountedFor = [&mirrorEntries](const QString &dest) {
        const QString prefix = dest + QLatin1Char(':');
        for (const MountEntry &e : mirrorEntries)
            if (e.fstype.contains(QLatin1String("sshfs")) && e.source.startsWith(prefix)) return true;
        return false;
    };
    auto toLocation = [&](const HostProfile &p, bool active) {
        Location loc;
        loc.kind = QStringLiteral("hermes");
        loc.hostId = p.id;
        loc.destination = p.isLocal() ? QString() : p.destination.trimmed();
        loc.options = p.options;
        loc.remote = !p.isLocal();
        loc.local = p.isLocal();
        loc.active = active;
        if (p.isLocal()) {
            loc.id = QStringLiteral("host:") + p.id;
            loc.label = QStringLiteral("This machine");
            loc.badge = QStringLiteral("Local Hermes");
            loc.path = QDir::homePath();
            loc.detail = QStringLiteral("Hermes runs on this computer (%1)").arg(QDir::homePath());
        } else {
            loc.id = QStringLiteral("host:") + p.id;
            loc.label = p.displayName();
            loc.badge = QStringLiteral("%1 Hermes").arg(p.displayName());
            loc.path = QStringLiteral("/");
            loc.mounted = mountedFor(loc.destination);
            loc.detail = QStringLiteral("Hermes on %1 (%2)").arg(p.displayName(), loc.destination);
        }
        return loc;
    };

    QList<Location> out;
    const HostProfile activeProfile = HostManager::profile(activeId);
    bool haveActive = false;
    if (activeProfile.isValid() && !activeProfile.id.isEmpty()) {
        out.append(toLocation(activeProfile, true));
        haveActive = true;
    }
    for (const HostProfile &p : all) {
        if (haveActive && p.id == activeProfile.id) continue;
        if (p.id == activeProfile.id) continue;
        out.append(toLocation(p, false));
    }
    return out;
}

QList<Location> Locations::sshConfigHosts() {
    QList<Location> out;
    const QStringList aliases = parseSshConfigHosts(readAll(sshConfigFile()));
    for (const QString &alias : aliases) {
        Location loc;
        loc.id = QStringLiteral("ssh:") + alias;
        loc.kind = QStringLiteral("ssh");
        loc.label = alias;
        loc.badge = QStringLiteral("SSH");
        loc.destination = alias;
        loc.path = QStringLiteral("/");
        loc.remote = true;
        loc.detail = QStringLiteral("SSH host from %1").arg(sshConfigFile());
        out.append(loc);
    }
    return out;
}

QList<Location> Locations::sshfsMounts() {
    QList<Location> out;
    const auto entries = parseMounts(readAll(mountsFile()));
    for (const MountEntry &e : entries) {
        if (!e.fstype.contains(QLatin1String("sshfs"))) continue;
        Location loc;
        loc.id = QStringLiteral("mount:") + e.target;
        loc.kind = QStringLiteral("mount");
        const QString label = QFileInfo(e.target).fileName().isEmpty() ? e.target : QFileInfo(e.target).fileName();
        loc.label = label;
        loc.badge = QStringLiteral("SSH mount");
        loc.path = e.target;       // local mount point: navigate directly
        loc.localPath = e.target;
        loc.local = true;
        // A mounted sshfs share is a remote location even though it is browsed
        // through a local mount point; the sidebar uses this to offer remote
        // context actions such as Unmount (issue #175).
        loc.remote = true;
        loc.mounted = true;
        const int colon = e.source.indexOf(QLatin1Char(':'));
        if (colon > 0) loc.destination = e.source.left(colon);
        loc.detail = QStringLiteral("%1 → %2").arg(e.source, e.target);
        out.append(loc);
    }
    return out;
}

QList<Location> Locations::sharesAndMounts() {
    QList<Location> out;
    const auto mountsEntriesList = parseMounts(readAll(mountsFile()));
    QSet<QString> mountedTargets;
    for (const MountEntry &e : mountsEntriesList) mountedTargets.insert(e.target);

    QSet<QString> seenTargets;
    for (const FstabShare &s : parseFstab(readAll(fstabFile()))) {
        if (seenTargets.contains(s.target)) continue;
        seenTargets.insert(s.target);
        Location loc;
        loc.id = QStringLiteral("fstab:") + s.target;
        loc.kind = QStringLiteral("fstab");
        const QString base = QFileInfo(s.target).fileName();
        loc.label = base.isEmpty() ? s.target : base;
        const QString fst = s.fstype.toUpper();
        loc.badge = fst;
        loc.path = s.target;
        loc.localPath = s.target;
        loc.mounted = mountedTargets.contains(s.target);
        loc.detail = QStringLiteral("%1\n%2 · %3").arg(
            s.source, s.fstype, loc.mounted ? QStringLiteral("mounted") : QStringLiteral("not mounted"));
        if (s.fstype.contains(QLatin1String("sshfs"))) {
            const int colon = s.source.indexOf(QLatin1Char(':'));
            if (colon > 0) {
                loc.destination = s.source.left(colon);
                loc.remote = true;
                loc.path = s.source.mid(colon + 1);
            }
        }
        out.append(loc);
    }
    for (const Location &m : sshfsMounts()) {
        bool duplicate = false;
        for (const Location &existing : out)
            if (existing.localPath == m.localPath && existing.mounted) duplicate = true;
        if (!duplicate) out.append(m);
    }
    return out;
}

QList<Location> Locations::bookmarks() {
    QList<Location> out;
    for (const Bookmark &b : savedBookmarks()) {
        Location loc;
        loc.id = QStringLiteral("bookmark:") + b.destination + QStringLiteral(":") + b.remotePath;
        loc.kind = QStringLiteral("bookmark");
        loc.label = b.name.isEmpty() ? b.destination : b.name;
        loc.badge = QStringLiteral("SSH bookmark");
        loc.destination = b.destination;
        loc.path = b.remotePath.isEmpty() ? QStringLiteral("/") : b.remotePath;
        loc.options = b.options;
        loc.remote = true;
        loc.mounted = RemoteMount::isMounted(RemoteMount::mountPointFor(b.destination, loc.path));
        loc.detail = QStringLiteral("%1:%2%3").arg(b.destination, loc.path,
                                                   loc.mounted ? QStringLiteral(" · mounted")
                                                               : QStringLiteral(" · not mounted"));
        out.append(loc);
    }
    return out;
}

Location Locations::connectLocation() {
    Location loc;
    loc.id = QStringLiteral("connect");
    loc.kind = QStringLiteral("connect");
    loc.label = QStringLiteral("Connect to server…");
    loc.detail = QStringLiteral("Mount a remote folder over sshfs (user space, needs an SSH key)");
    return loc;
}

QString Locations::fleetShareRoot() {
    const QString env = qEnvironmentVariable("CONSIGLIO_FLEET_SHARE").trimmed();
    if (!env.isEmpty()) return QDir::cleanPath(env);
    return QDir::cleanPath(QDir::home().filePath(QStringLiteral("fleet-share")));
}

bool Locations::fleetShareAvailable() {
    const QString root = fleetShareRoot();
    return QFileInfo(root).exists() && QFileInfo(QDir(root).filePath(QStringLiteral("consiglio-shares"))).isDir();
}

Location Locations::fleetShareLocation() {
    Location loc;
    loc.id = QStringLiteral("fleet:share");
    loc.kind = QStringLiteral("fleet");
    loc.label = QStringLiteral("Fleet share");
    loc.badge = QStringLiteral("All hosts");
    loc.path = QDir(fleetShareRoot()).filePath(QStringLiteral("consiglio-shares"));
    loc.local = true;
    loc.detail = QStringLiteral("Fleet-wide shared folder (%1) visible to every Hermes host")
                     .arg(fleetShareRoot());
    return loc;
}

QString Locations::stageToFleetShare(const QString &localDir, const QString &hostName,
                                     QString *error) {
    if (error) error->clear();
    const QString source = QDir::cleanPath(localDir);
    if (source.isEmpty() || !QFileInfo(source).isDir()) {
        if (error) *error = QStringLiteral("Local folder not found: %1").arg(source);
        return {};
    }
    if (!fleetShareAvailable()) {
        if (error)
            *error = QStringLiteral("Fleet share not available at %1 — is the fleet NFS share mounted?")
                         .arg(fleetShareRoot());
        return {};
    }
    QString host = hostName.trimmed();
    host.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    if (host.isEmpty()) host = QStringLiteral("local");
    const QString base = QFileInfo(source).fileName();
    if (base.isEmpty() || base == QLatin1String(".") || base == QLatin1String("..")) {
        if (error) *error = QStringLiteral("Cannot share that folder.");
        return {};
    }
    const QString shares = QDir(fleetShareRoot()).filePath(QStringLiteral("consiglio-shares"));
    const QString dest = QDir(shares).filePath(host + QLatin1Char('/') + base);
    if (QFileInfo(source).canonicalFilePath() == QFileInfo(dest).canonicalFilePath()
        || QDir::cleanPath(source) == QDir::cleanPath(dest)) {
        if (error) *error = QStringLiteral("That folder is already the fleet share copy.");
        return {};
    }
    if (!QDir().mkpath(QFileInfo(dest).absolutePath())) {
        if (error) *error = QStringLiteral("Could not create %1").arg(QFileInfo(dest).absolutePath());
        return {};
    }
    if (QDir(dest).exists() && !QDir(dest).removeRecursively()) {
        if (error) *error = QStringLiteral("Could not replace the previous fleet copy at %1").arg(dest);
        return {};
    }
    if (!QDir().mkpath(dest)) {
        if (error) *error = QStringLiteral("Could not create %1").arg(dest);
        return {};
    }
    QDirIterator it(source, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        const QString rel = QDir(source).relativeFilePath(info.absoluteFilePath());
        const QString target = QDir(dest).filePath(rel);
        if (info.isDir()) {
            if (!QDir().mkpath(target)) {
                if (error) *error = QStringLiteral("Could not copy folder %1").arg(target);
                return {};
            }
        } else if (info.isSymLink()) {
            QFile::link(info.symLinkTarget(), target);
        } else if (!QFile::copy(info.absoluteFilePath(), target)) {
            if (error) *error = QStringLiteral("Could not copy %1").arg(info.absoluteFilePath());
            return {};
        }
    }
    return dest;
}

QList<Location> Locations::discover(const QString &activeHostId) {
    QList<Location> out;
    out += localPlaces();
    out += localDevices();
    if (fleetShareAvailable()) out.append(fleetShareLocation());
    const QList<Location> hosts = hermesHosts(activeHostId);
    out += hosts;

    // Discovered SSH aliases, skipping ones already configured as Hermes hosts.
    QSet<QString> configured;
    for (const Location &h : hosts)
        if (!h.destination.isEmpty()) configured.insert(h.destination);
    for (const Location &ssh : sshConfigHosts()) {
        QSet<QString> aliases = configured;
        bool dup = false;
        const QString sshDest = ssh.destination;
        for (const QString &d : aliases) {
            if (d == sshDest) dup = true;
            // user@host also matches the bare alias
            if (d.section(QLatin1Char('@'), -1) == sshDest.section(QLatin1Char('@'), -1)) dup = true;
        }
        if (!dup) out.append(ssh);
    }
    out += sharesAndMounts();
    out.append(connectLocation());
    out += bookmarks();
    return out;
}

// ─── Optional LAN SSH discovery (explicit scan, never automatic) ──────────

void Locations::scanSshHosts(const QStringList &hosts, const QList<quint16> &ports,
                             QObject *context,
                             std::function<void(const QStringList &endpoints)> done,
                             int timeoutMs) {
    if (!context) return;
    struct State {
        int pending = 0;
        bool finished = false;
        QStringList found;
    };
    auto state = std::make_shared<State>();
    if (hosts.isEmpty() || ports.isEmpty()) {
        QTimer::singleShot(0, context, [done]() { if (done) done({}); });
        return;
    }
    auto finishIfDone = [state, done]() {
        if (state->finished || state->pending != 0) return;
        state->finished = true;
        std::sort(state->found.begin(), state->found.end());
        if (done) done(state->found);
    };
    for (const QString &host : hosts) {
        const QString h = host.trimmed();
        if (h.isEmpty()) continue;
        for (quint16 port : ports) {
            ++state->pending;
            auto *sock = new QTcpSocket(context);
            auto *timer = new QTimer(sock);
            timer->setSingleShot(true);
            auto finishedForSocket = std::make_shared<bool>(false);
            auto banner = std::make_shared<QByteArray>();
            auto complete = [sock, timer, finishedForSocket, state, finishIfDone]() {
                if (*finishedForSocket) return;
                *finishedForSocket = true;
                timer->stop();
                sock->abort();
                sock->deleteLater();
                --state->pending;
                finishIfDone();
            };
            QObject::connect(sock, &QTcpSocket::readyRead, sock,
                             [sock, h, port, state, banner, complete]() {
                banner->append(sock->readAll());
                if (banner->contains("SSH-")) {
                    state->found << (port == 22 ? h : QStringLiteral("%1:%2").arg(h).arg(port));
                    complete();
                }
            });
            QObject::connect(sock, &QTcpSocket::errorOccurred, sock, [complete](QAbstractSocket::SocketError) {
                complete();
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, [complete]() {
                complete();
            });
            QObject::connect(timer, &QTimer::timeout, sock, [complete]() { complete(); });
            timer->start(timeoutMs);
            sock->connectToHost(h, port);
        }
    }
}

// ─── Bookmarks ────────────────────────────────────────────────────────────

QList<Locations::Bookmark> Locations::savedBookmarks() {
    QList<Bookmark> out;
    const QByteArray raw = QSettings().value(QLatin1String(kBookmarksKey)).toByteArray();
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isArray()) return out;
    for (const auto &v : doc.array()) {
        const QJsonObject o = v.toObject();
        Bookmark b;
        b.name = o.value(QStringLiteral("name")).toString();
        b.destination = o.value(QStringLiteral("destination")).toString();
        b.remotePath = o.value(QStringLiteral("remotePath")).toString();
        if (b.remotePath.isEmpty()) b.remotePath = QStringLiteral("/");
        b.options = o.value(QStringLiteral("options")).toString();
        if (!b.destination.isEmpty()) out.append(b);
    }
    return out;
}

bool Locations::addBookmark(const Bookmark &b) {
    if (b.destination.trimmed().isEmpty()) return false;
    QList<Bookmark> all = savedBookmarks();
    bool replaced = false;
    for (Bookmark &existing : all) {
        if (existing.destination == b.destination
            && (existing.remotePath.isEmpty() ? QStringLiteral("/") : existing.remotePath)
                   == (b.remotePath.isEmpty() ? QStringLiteral("/") : b.remotePath)) {
            existing = b;
            if (existing.remotePath.isEmpty()) existing.remotePath = QStringLiteral("/");
            replaced = true;
            break;
        }
    }
    if (!replaced) all.append(b);
    QJsonArray arr;
    for (const Bookmark &x : all) {
        QJsonObject o;
        o[QStringLiteral("name")] = x.name.isEmpty() ? x.destination : x.name;
        o[QStringLiteral("destination")] = x.destination;
        o[QStringLiteral("remotePath")] = x.remotePath.isEmpty() ? QStringLiteral("/") : x.remotePath;
        o[QStringLiteral("options")] = x.options;
        arr.append(o);
    }
    QSettings s;
    s.setValue(QLatin1String(kBookmarksKey), QJsonDocument(arr).toJson(QJsonDocument::Compact));
    s.sync();
    return true;
}

bool Locations::removeBookmark(const QString &destination, const QString &remotePath) {
    QList<Bookmark> all = savedBookmarks();
    QList<Bookmark> kept;
    const QString wantedPath = remotePath.isEmpty() ? QStringLiteral("/") : remotePath;
    for (const Bookmark &b : all) {
        const QString bp = b.remotePath.isEmpty() ? QStringLiteral("/") : b.remotePath;
        if (b.destination == destination && bp == wantedPath) continue;
        kept.append(b);
    }
    QJsonArray arr;
    for (const Bookmark &x : kept) {
        QJsonObject o;
        o[QStringLiteral("name")] = x.name;
        o[QStringLiteral("destination")] = x.destination;
        o[QStringLiteral("remotePath")] = x.remotePath;
        o[QStringLiteral("options")] = x.options;
        arr.append(o);
    }
    QSettings s;
    s.setValue(QLatin1String(kBookmarksKey), QJsonDocument(arr).toJson(QJsonDocument::Compact));
    s.sync();
    return kept.size() != all.size();
}

// ─── Affinity rule ────────────────────────────────────────────────────────

bool Locations::destinationMatches(const HostProfile &host, const QString &destination) {
    if (host.isLocal()) return false;
    const QString a = host.destination.trimmed();
    const QString b = destination.trimmed();
    if (a.isEmpty() || b.isEmpty()) return false;
    if (a == b) return true;
    if (a.section(QLatin1Char('@'), -1) == b.section(QLatin1Char('@'), -1)) return true;
    return false;
}

WorkspacePlan Locations::resolveWorkspace(const HostProfile &host, bool locationRemote,
                                          const QString &destination, const QString &path) {
    WorkspacePlan plan;
    const QString cleanPath = path.trimmed().isEmpty() ? QDir::homePath() : QDir::cleanPath(path.trimmed());
    if (host.isLocal()) {
        if (!locationRemote) {
            plan.status = WorkspacePlan::Native;
            plan.workspacePath = cleanPath;
            return plan;
        }
        const QString dest = destination.trimmed();
        if (dest.isEmpty()) {
            plan.status = WorkspacePlan::Incompatible;
            plan.message = QStringLiteral("Choose a host for that remote folder first.");
            return plan;
        }
        plan.status = WorkspacePlan::MountRemote;
        plan.destination = dest;
        plan.remotePath = cleanPath;
        plan.workspacePath = RemoteMount::mountPointFor(dest, cleanPath);
        plan.message = QStringLiteral("Remote folder: mounted locally over sshfs for the Hermes on this machine.");
        return plan;
    }
    if (!locationRemote) {
        plan.status = WorkspacePlan::Incompatible;
        plan.switchToLocalOffered = true;
        plan.message = QStringLiteral(
            "The Hermes on %1 runs on another computer and can’t see folders on this computer. "
            "Switch this session to This machine to work on a local folder, or pick a folder on %1.")
            .arg(host.displayName());
        return plan;
    }
    if (!destinationMatches(host, destination)) {
        plan.status = WorkspacePlan::Incompatible;
        plan.message = QStringLiteral(
            "The Hermes on %1 can’t see a folder on %2. Pick a folder on %1, or share/mount it on %1 first.")
            .arg(host.displayName(), destination.trimmed().isEmpty() ? QStringLiteral("that host") : destination.trimmed());
        return plan;
    }
    plan.status = WorkspacePlan::Native;
    plan.workspacePath = cleanPath;
    plan.destination = destination.trimmed();
    plan.remotePath = cleanPath;
    plan.message = QStringLiteral("Remote folder on %1: the session’s Hermes host sees it natively.").arg(host.displayName());
    return plan;
}
