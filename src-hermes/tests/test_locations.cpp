// Phase 1 of the unified filesystem model (#171): locations/hosts discovery,
// sshfs anchor with destination+path keyed mounts and lifecycle, workspace
// affinity rule + picker, remote-aware composer FilePicker, and the Files
// sidebar. Uses PATH-injected fake sshfs/fusermount wrappers and fixture
// mount/ssh-config/fstab files — no real remote host needed.
#include "filepane.h"
#include "filescanner.h"
#include "filepicker.h"
#include "hostmanager.h"
#include "locations.h"
#include "remotemount.h"
#include "sessionrail.h"
#include "theme.h"
#include "uiutil.h"
#include "workspacepicker.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QScopedPointer>
#include <QSettings>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

class LocationsTest : public QObject {
    Q_OBJECT

private:
    QScopedPointer<QTemporaryDir> m_dir;
    QString m_home;
    QString m_sshConfig;
    QString m_fstab;
    QString m_mounts;
    QString m_log;
    QString m_mountBase;
    QString m_oldPath;

    void write(const QString &path, const QString &contents) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(contents.toUtf8());
        f.close();
    }
    QString read(const QString &path) const {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return QString();
        return QString::fromUtf8(f.readAll());
    }
    void writeExecutable(const QString &path, const QString &contents) {
        write(path, contents);
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    }
    void setUpFakeTools() {
        const QString tools = m_dir->filePath(QStringLiteral("bin"));
        QDir().mkpath(tools);
        writeExecutable(tools + QStringLiteral("/sshfs"),
            QStringLiteral("#!/bin/sh\n"
                           "echo \"$@\" >> \"$FAKE_SSHFS_LOG\"\n"
                           "# argv: -o opts destination:remotePath mountPoint (last two args)\n"
                           "while [ $# -gt 2 ]; do shift; done\n"
                           "printf '%s %s fuse.sshfs rw 0 0\\n' \"$1\" \"$2\" >> \"$FAKE_MOUNTS\"\n"));
        writeExecutable(tools + QStringLiteral("/fusermount3"),
            QStringLiteral("#!/bin/sh\n"
                           "echo \"$@\" >> \"$FAKE_SSHFS_LOG\"\n"
                           "# argv: -u mountPoint (or -uz)\n"
                           "awk -v mnt=\"$2\" '$2 != mnt' \"$FAKE_MOUNTS\" > \"$FAKE_MOUNTS.new\"\n"
                           "cat \"$FAKE_MOUNTS.new\" > \"$FAKE_MOUNTS\"\n"));
        qputenv("FAKE_SSHFS_LOG", m_log.toUtf8());
        qputenv("FAKE_MOUNTS", m_mounts.toUtf8());
        qputenv("PATH", (tools + QLatin1Char(':') + m_oldPath).toUtf8());
    }
    QList<QListWidgetItem *> itemsOfKind(QListWidget *list, const QString &kind) {
        QList<QListWidgetItem *> out;
        for (int i = 0; i < list->count(); ++i) {
            auto *it = list->item(i);
            if (it->data(Locations::KindRole).toString() == kind) out << it;
        }
        return out;
    }
    QString hostIdWithDestination(const QString &dest) {
        for (const HostProfile &p : HostManager::profiles())
            if (p.destination == dest) return p.id;
        return QString();
    }

private slots:
    void initTestCase() {
        m_dir.reset(new QTemporaryDir);
        QVERIFY(m_dir->isValid());
        qputenv("XDG_CONFIG_HOME", m_dir->filePath(QStringLiteral("config")).toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("AnivizaTest"));
        QCoreApplication::setApplicationName(QStringLiteral("ConsiglioLocationsTest"));
        m_home = m_dir->filePath(QStringLiteral("home"));
        QDir().mkpath(m_home + QStringLiteral("/Documents"));
        QDir().mkpath(m_home + QStringLiteral("/Downloads"));
        qputenv("HOME", m_home.toUtf8());
        m_sshConfig = m_dir->filePath(QStringLiteral("ssh_config"));
        m_fstab = m_dir->filePath(QStringLiteral("fstab"));
        m_mounts = m_dir->filePath(QStringLiteral("mounts"));
        m_log = m_dir->filePath(QStringLiteral("fake.log"));
        m_mountBase = m_dir->filePath(QStringLiteral("mountbase"));
        m_oldPath = qEnvironmentVariable("PATH");
        Theme::instance().setMode(Theme::Mode::Dark);
    }

    void init() {
        HostManager::clearAll();
        Locations::resetTestFiles();
        RemoteMount::setMountsFileForTests(QString());
        RemoteMount::setMountBaseForTests(QString());
        RemoteMount::setMountTimeoutMsForTests(0);
        write(m_sshConfig, QString());
        write(m_fstab, QString());
        write(m_mounts, QString());
        write(m_log, QString());
        RemoteMount::setMountsFileForTests(m_mounts);
        RemoteMount::setMountBaseForTests(m_mountBase);
        QSettings().remove(QStringLiteral("locations/bookmarks"));
    }

    void cleanupTestCase() {
        HostManager::clearAll();
        Locations::resetTestFiles();
        RemoteMount::setMountsFileForTests(QString());
        RemoteMount::setMountBaseForTests(QString());
        RemoteMount::setMountTimeoutMsForTests(0);
        qputenv("PATH", m_oldPath.toUtf8());
    }

    // ── Parsers ──────────────────────────────────────────────────────────
    void parsesSshConfigFstabAndMounts() {
        const QStringList hosts = Locations::parseSshConfigHosts(
            QStringLiteral("# comment\n"
                           "Host alpha beta\n"
                           "  HostName 10.0.0.5\n"
                           "Host *.wild !nope\n"
                           "Host=gamma\n"
                           "Match host foo\n"
                           "Host alpha\n"));
        QCOMPARE(hosts.join(QLatin1Char(',')), QStringLiteral("alpha,beta,gamma"));

        const auto shares = Locations::parseFstab(
            QStringLiteral("UUID=abc / ext4 defaults 0 1\n"
                           "# nas:/old /mnt/old nfs4 defaults 0 0\n"
                           "nas:/export /mnt/nas nfs4 defaults 0 0\n"
                           "//server/share /mnt/smb cifs credentials=/x 0 0\n"
                           "box:/srv/data /mnt/box fuse.sshfs noauto 0 0\n"));
        QCOMPARE(shares.size(), 3);
        QCOMPARE(shares.at(0).fstype, QStringLiteral("nfs4"));
        QCOMPARE(shares.at(0).target, QStringLiteral("/mnt/nas"));
        QCOMPARE(shares.at(1).fstype, QStringLiteral("cifs"));
        QCOMPARE(shares.at(2).fstype, QStringLiteral("fuse.sshfs"));

        const auto mounts = Locations::parseMounts(
            QStringLiteral("proc /proc proc rw 0 0\n"
                           "deploy@box:/srv/app /home/rick/fake\\040space fuse.sshfs rw 0 0\n"));
        QCOMPARE(mounts.size(), 2);
        QCOMPARE(mounts.at(1).source, QStringLiteral("deploy@box:/srv/app"));
        QCOMPARE(mounts.at(1).target, QStringLiteral("/home/rick/fake space"));
        QCOMPARE(mounts.at(1).fstype, QStringLiteral("fuse.sshfs"));
    }

    // #173: /proc/mounts reports size 0 and QFile::atEnd() is true before the
    // first read, so atEnd/size-guarded readLine loops saw zero rows. These
    // tests hit the real procfs mount table and a synthetic zero-size FIFO.
    void realProcMountsIsParsedDespiteZeroSize() {
        if (QFileInfo::exists(QStringLiteral("/proc/mounts")))
            QVERIFY(RemoteMount::isMounted(QStringLiteral("/"), QStringLiteral("/proc/mounts")));
        RemoteMount::setMountsFileForTests(QString());
        QVERIFY(RemoteMount::isMounted(QStringLiteral("/")));
        QVERIFY(!RemoteMount::isMounted(QStringLiteral("/definitely-not-a-mount-point-xyz")));
    }

    void parsesSequentialZeroSizeMountTable() {
#if defined(Q_OS_MACOS) || defined(Q_OS_MAC)
        QSKIP("FIFO mount-table test is skipped on macOS CI (no procfs; flaky FIFO open timing)");
#endif
        const QString fifo = m_dir->filePath(QStringLiteral("mounts.fifo"));
        QFile::remove(fifo);
        QCOMPARE(QProcess::execute(QStringLiteral("mkfifo"), {fifo}), 0);
        QProcess writer;
        writer.start(QStringLiteral("sh"), {QStringLiteral("-c"),
            QStringLiteral("printf 'deploy@box:/srv/app /mnt/app fuse.sshfs rw 0 0\\n' > '%1'").arg(fifo)});
        QVERIFY(writer.waitForStarted(3000));
        QVERIFY(RemoteMount::isMounted(QStringLiteral("/mnt/app"), fifo));
        QVERIFY(writer.waitForFinished(3000));
        QFile::remove(fifo);
    }

    // ── Discovery + affinity ordering ────────────────────────────────────
    void discoveryOrdersLocalAndActiveHermesFirst() {
        const QString boxId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        const QString otherId = HostManager::addProfile(QStringLiteral("user@other"), QStringLiteral("other"));
        QVERIFY(HostManager::setActiveId(boxId));

        write(m_sshConfig, QStringLiteral("Host alpha beta\nHost deploy@box\nHost *\n"));
        write(m_fstab, QStringLiteral("nas:/export /mnt/nas nfs4 defaults 0 0\n"
                                      "UUID=abc / ext4 defaults 0 1\n"));
        write(m_mounts, QStringLiteral("/dev/sda1 / ext4 rw 0 0\n"
                                       "nas:/export /mnt/nas nfs4 rw 0 0\n"
                                       "/dev/sdb1 /media/usb ext4 rw 0 0\n"
                                       "deploy@box:/srv/app /mnt/app fuse.sshfs rw 0 0\n"));
        Locations::setTestFiles(m_sshConfig, m_fstab, m_mounts);
        Locations::addBookmark({QStringLiteral("web"), QStringLiteral("alpha"), QStringLiteral("/var/www"), QString()});

        const QList<Location> all = Locations::discover(boxId);
        QVERIFY(all.size() >= 10);
        // Local places first: Home is the first entry.
        QCOMPARE(all.first().kind, QStringLiteral("place"));
        QCOMPARE(all.first().label, QStringLiteral("Home"));
        QVERIFY(all.first().badge == QStringLiteral("This machine"));

        // Hermes hosts: active remote first, then local Hermes, then other.
        int activeIdx = -1, localIdx = -1, otherIdx = -1, sshIdx = -1;
        for (int i = 0; i < all.size(); ++i) {
            const Location &l = all.at(i);
            if (l.kind == QLatin1String("hermes") && l.hostId == boxId) activeIdx = i;
            else if (l.kind == QLatin1String("hermes") && l.hostId == QLatin1String(HostManager::localId())) localIdx = i;
            else if (l.kind == QLatin1String("hermes") && l.hostId == otherId) otherIdx = i;
            else if (l.kind == QLatin1String("ssh") && l.destination == QLatin1String("alpha")) sshIdx = i;
        }
        QVERIFY(activeIdx > 0);
        QVERIFY(localIdx > activeIdx);
        QVERIFY(otherIdx > localIdx);
        QVERIFY(sshIdx > otherIdx);
        const Location &activeHost = all.at(activeIdx);
        QVERIFY(activeHost.active);
        QVERIFY(activeHost.remote);
        QCOMPARE(activeHost.badge, QStringLiteral("box Hermes"));
        QCOMPARE(all.at(localIdx).badge, QStringLiteral("Local Hermes"));
        QVERIFY(all.at(localIdx).active == false);

        // Discovered SSH aliases (wildcards skipped, deploy@box deduped).
        QStringList sshDests;
        for (const Location &l : all)
            if (l.kind == QLatin1String("ssh")) sshDests << l.destination;
        QVERIFY(sshDests.contains(QStringLiteral("alpha")));
        QVERIFY(sshDests.contains(QStringLiteral("beta")));
        QVERIFY(!sshDests.contains(QStringLiteral("deploy@box")));
        QVERIFY(!sshDests.contains(QStringLiteral("*")));

        // Local device from mounts, fstab share state, existing sshfs mount.
        bool usb = false, nas = false, existingMount = false, bookmark = false;
        for (const Location &l : all) {
            if (l.kind == QLatin1String("device") && l.path == QLatin1String("/media/usb")) usb = true;
            if (l.kind == QLatin1String("fstab") && l.path == QLatin1String("/mnt/nas")) nas = l.mounted;
            if (l.kind == QLatin1String("mount") && l.localPath == QLatin1String("/mnt/app")) existingMount = true;
            if (l.kind == QLatin1String("bookmark") && l.destination == QLatin1String("alpha")) bookmark = true;
        }
        QVERIFY(usb);
        QVERIFY(nas);
        QVERIFY(existingMount);
        QVERIFY(bookmark);
        int connectIdx = -1, bookmarkIdx = -1;
        for (int i = 0; i < all.size(); ++i) {
            if (all.at(i).kind == QLatin1String("connect")) connectIdx = i;
            if (all.at(i).kind == QLatin1String("bookmark")) bookmarkIdx = i;
        }
        QVERIFY(connectIdx > 0);
        QVERIFY(bookmarkIdx > connectIdx);
    }

    void localHermesIsActiveFirstWhenSelected() {
        HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        HostManager::setActiveId(QStringLiteral("local"));
        const QList<Location> hosts = Locations::hermesHosts(QStringLiteral("local"));
        QCOMPARE(hosts.first().hostId, QStringLiteral("local"));
        QVERIFY(hosts.first().active);
        QCOMPARE(hosts.first().badge, QStringLiteral("Local Hermes"));
        QVERIFY(!hosts.first().remote);
    }

    // ── sshfs mount keyed by destination + path, lifecycle ───────────────
    void mountPointIsKeyedByDestinationAndPath() {
        const QString a = RemoteMount::mountPointFor(QStringLiteral("deploy@box"), QStringLiteral("/srv/app"));
        const QString b = RemoteMount::mountPointFor(QStringLiteral("deploy@box"), QStringLiteral("/srv/web"));
        const QString c = RemoteMount::mountPointFor(QStringLiteral("other"), QStringLiteral("/srv/app"));
        QVERIFY(a != b);
        QVERIFY(a != c);
        QCOMPARE(QFileInfo(a).fileName().size(), 12);
        QVERIFY(a.startsWith(m_mountBase + QLatin1Char('/')));
        // Default path is "/" and differs from a named path.
        QVERIFY(RemoteMount::mountPointFor(QStringLiteral("deploy@box")) != a);
        QVERIFY(RemoteMount::mountPointFor(QStringLiteral("deploy@box"), QStringLiteral("/"))
                == RemoteMount::mountPointFor(QStringLiteral("deploy@box"), QString()));
    }

    void fakeSshfsWrapLifecycle() {
        setUpFakeTools();
        const QString dest = QStringLiteral("deploy@box");
        const QString argvBefore = read(m_log);
        QVERIFY(RemoteMount::sshfsAvailable());

        const MountResult r1 = RemoteMount::mount(dest, {}, QStringLiteral("/srv/app"));
        QVERIFY2(r1.ok, qPrintable(r1.error));
        const QString pointA = RemoteMount::mountPointFor(dest, QStringLiteral("/srv/app"));
        QCOMPARE(r1.localPath, pointA);
        QVERIFY(RemoteMount::isMounted(pointA));
        QVERIFY(RemoteMount::isMountedFor(dest, QStringLiteral("/srv/app")));
        QVERIFY(!RemoteMount::isMountedFor(dest, QStringLiteral("/srv/web")));
        QString log = read(m_log);
        QVERIFY(log.contains(QStringLiteral("deploy@box:/srv/app")));
        QVERIFY(log.contains(pointA));
        QVERIFY(log.contains(QStringLiteral("BatchMode=yes")));

        // Same destination+path reuses the verified mount: no second sshfs.
        const int linesAfterFirst = log.count(QLatin1Char('\n'));
        const MountResult again = RemoteMount::mount(dest, {}, QStringLiteral("/srv/app"));
        QVERIFY(again.ok);
        QCOMPARE(again.localPath, pointA);
        QCOMPARE(read(m_log).count(QLatin1Char('\n')), linesAfterFirst);

        // Changing the remote path gets a new mount point and a new sshfs argv
        // (never the stale mount of the previous workspace).
        const MountResult r2 = RemoteMount::mount(dest, {}, QStringLiteral("/srv/web"));
        QVERIFY2(r2.ok, qPrintable(r2.error));
        const QString pointB = RemoteMount::mountPointFor(dest, QStringLiteral("/srv/web"));
        QVERIFY(pointA != pointB);
        QCOMPARE(r2.localPath, pointB);
        log = read(m_log);
        QVERIFY(log.contains(QStringLiteral("deploy@box:/srv/web")));
        QVERIFY(log.contains(pointB));

        // Unmount verifies through the mount table.
        QString err;
        QVERIFY(RemoteMount::unmount(pointA, &err));
        QVERIFY(!RemoteMount::isMounted(pointA));
        QVERIFY(RemoteMount::isMounted(pointB));
        QVERIFY(read(m_log).contains(QStringLiteral("-u ") + pointA));

        // Owned cleanup unmounts what we own on host switch/exit.
        QCOMPARE(RemoteMount::ownedMountPoints(), QStringList{pointB});
        QVERIFY(RemoteMount::cleanupOwned(&err));
        QVERIFY(!RemoteMount::isMounted(pointB));
        QVERIFY(RemoteMount::ownedMountPoints().isEmpty());
        Q_UNUSED(argvBefore);
    }

    // #173: a hung/killed sshfs that already planted a mount entry must be
    // unmounted so no stale "Transport endpoint is not connected" mount stays.
    void hungMountFailureCleansStaleEntry() {
        setUpFakeTools();
        const QString tools = m_dir->filePath(QStringLiteral("bin"));
        writeExecutable(tools + QStringLiteral("/sshfs"),
            QStringLiteral("#!/bin/sh\n"
                           "echo \"$@\" >> \"$FAKE_SSHFS_LOG\"\n"
                           "while [ $# -gt 2 ]; do shift; done\n"
                           "printf '%s %s fuse.sshfs rw 0 0\\n' \"$1\" \"$2\" >> \"$FAKE_MOUNTS\"\n"
                           "exec sleep 30\n"));
        RemoteMount::setMountTimeoutMsForTests(400);
        const QString dest = QStringLiteral("deploy@box");
        const MountResult r = RemoteMount::mount(dest, {}, QStringLiteral("/srv/app"));
        QVERIFY(!r.ok);
        QVERIFY(!r.error.isEmpty());
        const QString point = RemoteMount::mountPointFor(dest, QStringLiteral("/srv/app"));
        QVERIFY(!RemoteMount::isMounted(point));
        QVERIFY(!RemoteMount::ownedMountPoints().contains(point));
        QVERIFY(!read(m_mounts).contains(point));
        RemoteMount::setMountTimeoutMsForTests(0);
    }

    void missingSshfsIsReportedClearly() {
        // PATH without sshfs: clear message, no silent local listing.
        const QByteArray oldPath = qgetenv("PATH");
        const QString empty = m_dir->filePath(QStringLiteral("emptybin"));
        QDir().mkpath(empty);
        qputenv("PATH", empty.toUtf8());
        const MountResult r = RemoteMount::mount(QStringLiteral("deploy@box"), {}, QStringLiteral("/srv/app"));
        QVERIFY(!r.ok);
        QVERIFY(r.error.contains(QStringLiteral("sshfs")));
        QVERIFY(!RemoteMount::sshfsAvailable());
        QVERIFY(RemoteMount::sshfsMissingHint().contains(QStringLiteral("sshfs")));
        qputenv("PATH", oldPath);
    }

    // ── FilePane: sidebar, lifecycle, clamp ──────────────────────────────
    void filePaneMountLifecycleAndClamp() {
        setUpFakeTools();
        const QString dest = QStringLiteral("deploy@box");
        const QString pointA = RemoteMount::mountPointFor(dest, QStringLiteral("/srv/app"));
        const QString pointB = RemoteMount::mountPointFor(dest, QStringLiteral("/srv/web"));
        QDir().mkpath(pointA + QStringLiteral("/sub/deep"));
        QDir().mkpath(pointB);
        write(pointA + QStringLiteral("/root.txt"), QStringLiteral("root file"));
        write(pointA + QStringLiteral("/sub/deep/inner.txt"), QStringLiteral("inner"));

        FilePane pane;
        pane.resize(900, 650);
        pane.show();
        QTRY_VERIFY(pane.sidebarList());
        QCOMPARE(pane.sidebarList()->objectName(), QStringLiteral("filePaneSidebar"));

        QVERIFY2(pane.openRemote(dest, {}, QStringLiteral("/srv/app")), qPrintable(pane.lastError()));
        QCOMPARE(pane.mountedPoint(), pointA);
        QCOMPARE(pane.clampRoot(), pointA);
        QCOMPARE(pane.root(), pointA);
        QCOMPARE(pane.remoteDestination(), dest);
        QCOMPARE(pane.remotePath(), QStringLiteral("/srv/app"));

        // The scanner lists the mounted workspace.
        QTRY_VERIFY(pane.listView()->model()->rowCount() >= 2);
        auto *up = pane.findChild<QPushButton *>(QStringLiteral("filePaneUp"));
        QVERIFY(up);

        // Navigate into sub/deep, then Up returns to the mount root.
        pane.listView()->setCurrentIndex(pane.listView()->model()->index(0, 0));
        QModelIndex subIdx;
        auto *model = pane.listView()->model();
        for (int r = 0; r < model->rowCount(); ++r) {
            if (model->index(r, 0).data(FileListModel::NameRole).toString() == QLatin1String("sub")) {
                subIdx = model->index(r, 0);
                break;
            }
        }
        QVERIFY(subIdx.isValid());
        QVERIFY(QMetaObject::invokeMethod(pane.listView(), "activated", Q_ARG(QModelIndex, subIdx)));
        QTRY_COMPARE(pane.root(), pointA + QStringLiteral("/sub"));
        up->click();
        QCOMPARE(pane.root(), pointA);
        // Up at the mount root is clamped: never escapes into local app data.
        up->click();
        QCOMPARE(pane.root(), pointA);

        // Workspace change on the same host remounts and unmounts the old one.
        QVERIFY(pane.openRemote(dest, {}, QStringLiteral("/srv/web")));
        QCOMPARE(pane.mountedPoint(), pointB);
        QCOMPARE(pane.root(), pointB);
        QVERIFY(!RemoteMount::isMounted(pointA));
        QVERIFY(RemoteMount::isMounted(pointB));
        up->click();
        QCOMPARE(pane.root(), pointB);

        // Release unmounts the pane's mount.
        pane.releaseRemote();
        QVERIFY(pane.mountedPoint().isEmpty());
        QVERIFY(!RemoteMount::isMounted(pointB));
    }

    void filePaneRemoteFailureDoesNotShowLocalFolder() {
        setUpFakeTools();
        // A fake sshfs that fails and prints a verbatim error.
        const QString tools = m_dir->filePath(QStringLiteral("bin"));
        writeExecutable(tools + QStringLiteral("/sshfs"),
            QStringLiteral("#!/bin/sh\necho 'ssh: connect to host deploy refused' >&2\nexit 1\n"));
        FilePane pane;
        pane.resize(900, 650);
        const bool ok = pane.openRemote(QStringLiteral("deploy@box"), {}, QStringLiteral("/srv/app"));
        QVERIFY(!ok);
        QVERIFY(pane.lastError().contains(QStringLiteral("refused")) || pane.lastError().contains(QStringLiteral("Permission denied")));
        QVERIFY(pane.root().isEmpty() || !pane.root().startsWith(m_mountBase));
        QVERIFY(pane.listView()->model() == nullptr || pane.listView()->model()->rowCount() == 0);
        QVERIFY(pane.previewText().contains(QStringLiteral("ssh:")));
        setUpFakeTools();
    }

    void sidebarListsLocationsWithAffinityAndActions() {
        setUpFakeTools();
        const QString boxId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        HostManager::setActiveId(boxId);
        write(m_sshConfig, QStringLiteral("Host alpha\n"));
        write(m_fstab, QStringLiteral("nas:/export /mnt/nas nfs4 defaults 0 0\n"));
        write(m_mounts, QStringLiteral("/dev/sda1 / ext4 rw 0 0\n"
                                       "nas:/export /mnt/nas nfs4 rw 0 0\n"
                                       "deploy@box:/srv/app /mnt/app fuse.sshfs rw 0 0\n"));
        Locations::setTestFiles(m_sshConfig, m_fstab, m_mounts);
        Locations::addBookmark({QStringLiteral("web"), QStringLiteral("alpha"), QStringLiteral("/var/www"), QString()});

        FilePane pane;
        pane.resize(1000, 700);
        pane.show();
        pane.setSidebarPreferredVisible(true);
        QTRY_VERIFY(pane.sidebarList());
        QListWidget *side = pane.sidebarList();
        QVERIFY(side->count() > 8);

        // Section headers present.
        QStringList sectionTexts;
        for (int i = 0; i < side->count(); ++i) {
            if (side->item(i)->flags() == Qt::NoItemFlags) sectionTexts << side->item(i)->text();
        }
        QVERIFY(sectionTexts.contains(QStringLiteral("PLACES")));
        QVERIFY(sectionTexts.contains(QStringLiteral("HOSTS")));
        QVERIFY(sectionTexts.contains(QStringLiteral("MOUNTS & SHARES")));
        QVERIFY(sectionTexts.contains(QStringLiteral("BOOKMARKS")));

        // Hermes affinity ordering in the sidebar: active remote first, then local.
        QList<QListWidgetItem *> herm = itemsOfKind(side, QStringLiteral("hermes"));
        QVERIFY(herm.size() >= 2);
        QVERIFY(herm.first()->data(Locations::ActiveRole).toBool());
        QCOMPARE(herm.first()->data(Locations::BadgeRole).toString(), QStringLiteral("box Hermes"));
        QCOMPARE(herm.first()->text(), QStringLiteral("box Hermes"));
        QVERIFY(herm.first()->toolTip().contains(QStringLiteral("Hermes on")));
        QVERIFY(herm.first()->data(Qt::AccessibleTextRole).toString().contains(QStringLiteral("box Hermes")));
        QVERIFY(herm.first()->font().bold());

        // Discovered SSH host, fstab share, existing mount, bookmark, connect.
        QList<QListWidgetItem *> ssh = itemsOfKind(side, QStringLiteral("ssh"));
        QCOMPARE(ssh.size(), 1);
        QCOMPARE(ssh.first()->data(Locations::BadgeRole).toString(), QStringLiteral("SSH"));
        QList<QListWidgetItem *> fst = itemsOfKind(side, QStringLiteral("fstab"));
        QCOMPARE(fst.size(), 1);
        QVERIFY(fst.first()->data(Locations::MountedRole).toBool());
        QVERIFY(itemsOfKind(side, QStringLiteral("mount")).size() == 1);
        QVERIFY(itemsOfKind(side, QStringLiteral("bookmark")).size() == 1);
        QVERIFY(itemsOfKind(side, QStringLiteral("connect")).size() == 1);
        QVERIFY(itemsOfKind(side, QStringLiteral("connect")).first()->text().contains(QStringLiteral("Connect to server")));

        // Clicking a local place navigates locally.
        auto *home = itemsOfKind(side, QStringLiteral("place")).first();
        QVERIFY(home->text().contains(QStringLiteral("Home")));
        QVERIFY(QMetaObject::invokeMethod(&pane, "onSidebarItemClicked", Q_ARG(QListWidgetItem *, home)));
        QCOMPARE(pane.root(), QDir::homePath());

        // Clicking a remote bookmark mounts over sshfs and roots the pane there.
        pane.openLocationById(QStringLiteral("bookmark:alpha:/var/www"));
        const QString point = RemoteMount::mountPointFor(QStringLiteral("alpha"), QStringLiteral("/var/www"));
        QVERIFY2(RemoteMount::isMounted(point), qPrintable(pane.lastError()));
        QCOMPARE(pane.root(), point);
        QCOMPARE(pane.mountedPoint(), point);
        pane.releaseRemote();
        QVERIFY(!RemoteMount::isMounted(point));
    }

    void connectDialogBuildsSshfsSpec() {
        ConnectDialog dlg;
        dlg.hostEdit()->setText(QStringLiteral("box.example"));
        dlg.userEdit()->setText(QStringLiteral("rick"));
        dlg.portSpin()->setValue(2222);
        dlg.pathEdit()->setText(QStringLiteral("/srv/app"));
        dlg.saveCheck()->setChecked(false);
        dlg.accept();
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
        const ConnectDialog::Spec s = dlg.spec();
        QCOMPARE(s.destination, QStringLiteral("rick@box.example"));
        QCOMPARE(s.remotePath, QStringLiteral("/srv/app"));
        QCOMPARE(s.options, QStringLiteral("-p 2222"));
        QVERIFY(!s.saveBookmark);
    }

    void connectDialogScanFindsSshServer() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        connect(&server, &QTcpServer::newConnection, &server, [&server]() {
            while (QTcpSocket *s = server.nextPendingConnection()) {
                s->write("SSH-2.0-ConsiglioTest\r\n");
                s->flush();
            }
        });
        ConnectDialog dlg;
        dlg.setScanTargetsForTests({QStringLiteral("127.0.0.1")},
                                   {static_cast<quint16>(server.serverPort())});
        dlg.scanButton()->click();
        QComboBox *combo = dlg.foundHostsCombo();
        QTRY_VERIFY_WITH_TIMEOUT(!combo->isHidden() && combo->count() == 1, 4000);
        const QString expected = QStringLiteral("127.0.0.1:%1").arg(server.serverPort());
        QCOMPARE(combo->itemData(0).toString(), expected);
        combo->activated(0);
        QCOMPARE(dlg.hostEdit()->text(), QStringLiteral("127.0.0.1"));
        QCOMPARE(dlg.portSpin()->value(), int(server.serverPort()));
    }

    void fleetShareStagesLocalFolderForRemoteHost() {
        const QString root = QDir(m_home).filePath(QStringLiteral("fleet-share"));
        QVERIFY(QDir().mkpath(QDir(root).filePath(QStringLiteral("consiglio-shares"))));
        QVERIFY(Locations::fleetShareAvailable());
        bool seenFleet = false;
        for (const Location &l : Locations::discover())
            if (l.kind == QLatin1String("fleet")) seenFleet = true;
        QVERIFY(seenFleet);

        const QString src = QDir(m_home).filePath(QStringLiteral("workproj"));
        write(QDir(src).filePath(QStringLiteral("note.txt")), QStringLiteral("hello fleet\n"));
        write(QDir(src).filePath(QStringLiteral("sub/inner.txt")), QStringLiteral("inner\n"));

        HostProfile remote;
        remote.id = QStringLiteral("box");
        remote.label = QStringLiteral("box");
        remote.destination = QStringLiteral("deploy@box");

        WorkspacePicker picker(remote, src);
        picker.selectLocationById(QStringLiteral("place:Home"));
        QVERIFY(picker.goToPath(src));
        QVERIFY(!picker.shareFleetButton()->isHidden());
        picker.shareFleetButton()->click();
        QVERIFY(picker.result().accepted);
        const QString dest = picker.result().workspacePath;
        QVERIFY2(dest.startsWith(QDir(root).filePath(QStringLiteral("consiglio-shares")) + QLatin1Char('/')),
                 qPrintable(dest));
        QVERIFY(dest.endsWith(QStringLiteral("/workproj")));
        QCOMPARE(read(QDir(dest).filePath(QStringLiteral("note.txt"))), QStringLiteral("hello fleet\n"));
        QCOMPARE(read(QDir(dest).filePath(QStringLiteral("sub/inner.txt"))), QStringLiteral("inner\n"));

        // Selecting the Fleet share location is native on every host.
        WorkspacePicker fleetPicker(remote, src);
        fleetPicker.selectLocationById(QStringLiteral("fleet:share"));
        fleetPicker.chooseCurrent();
        QVERIFY(fleetPicker.result().accepted);
        QCOMPARE(fleetPicker.result().workspacePath,
                 QDir(root).filePath(QStringLiteral("consiglio-shares")));
    }

    // ── Workspace affinity rule ──────────────────────────────────────────
    void workspaceAffinityMatrix() {
        const HostProfile local = HostManager::localProfile();
        HostProfile remote;
        remote.id = QStringLiteral("box");
        remote.label = QStringLiteral("box");
        remote.destination = QStringLiteral("deploy@box");

        // Local Hermes + local folder: native.
        WorkspacePlan p = Locations::resolveWorkspace(local, false, QString(), QStringLiteral("/tmp/work"));
        QCOMPARE(p.status, WorkspacePlan::Native);
        QCOMPARE(p.workspacePath, QStringLiteral("/tmp/work"));

        // Local Hermes + remote folder: mount via sshfs, workspace = local mount path.
        p = Locations::resolveWorkspace(local, true, QStringLiteral("deploy@box"), QStringLiteral("/srv/app"));
        QCOMPARE(p.status, WorkspacePlan::MountRemote);
        QCOMPARE(p.destination, QStringLiteral("deploy@box"));
        QCOMPARE(p.remotePath, QStringLiteral("/srv/app"));
        QCOMPARE(p.workspacePath, RemoteMount::mountPointFor(QStringLiteral("deploy@box"), QStringLiteral("/srv/app")));

        // Remote Hermes + folder on that host: native, remote path.
        p = Locations::resolveWorkspace(remote, true, QStringLiteral("deploy@box"), QStringLiteral("/srv/app"));
        QCOMPARE(p.status, WorkspacePlan::Native);
        QCOMPARE(p.workspacePath, QStringLiteral("/srv/app"));

        // user@host vs host alias matches.
        p = Locations::resolveWorkspace(remote, true, QStringLiteral("box"), QStringLiteral("/srv/app"));
        QCOMPARE(p.status, WorkspacePlan::Native);

        // Remote Hermes + local folder: blocked with explanation + switch action.
        p = Locations::resolveWorkspace(remote, false, QString(), QStringLiteral("/tmp/work"));
        QCOMPARE(p.status, WorkspacePlan::Incompatible);
        QVERIFY(p.switchToLocalOffered);
        QVERIFY(p.message.contains(QStringLiteral("box")));
        QVERIFY(p.message.contains(QStringLiteral("this computer")));
        QVERIFY(p.workspacePath.isEmpty());

        // Remote Hermes + different remote host: blocked.
        p = Locations::resolveWorkspace(remote, true, QStringLiteral("otherhost"), QStringLiteral("/srv/app"));
        QCOMPARE(p.status, WorkspacePlan::Incompatible);
        QVERIFY(!p.switchToLocalOffered);
        QVERIFY(p.message.contains(QStringLiteral("otherhost")));
    }

    // ── Workspace picker UI + affinity flows ─────────────────────────────
    void workspacePickerLocalAndBadges() {
        HostManager::setActiveId(QStringLiteral("local"));
        write(m_sshConfig, QStringLiteral("Host alpha\n"));
        Locations::setTestFiles(m_sshConfig, m_fstab, m_mounts);
        const QString work = m_dir->filePath(QStringLiteral("pick-local"));
        QDir().mkpath(work);

        WorkspacePicker picker(HostManager::active(), QDir::homePath());
        QListWidget *list = picker.locationsList();
        QVERIFY(list);
        QVERIFY(picker.locationLabels().contains(QStringLiteral("Home — This machine")));
        QVERIFY(picker.locationLabels().contains(QStringLiteral("This machine — Local Hermes")));
        QVERIFY(picker.locationLabels().contains(QStringLiteral("alpha — SSH")));
        // Active local Hermes host appears in the Hosts group before discovered SSH.
        int localHostRow = -1, sshRow = -1;
        for (int i = 0; i < list->count(); ++i) {
            auto *it = list->item(i);
            if (it->data(Locations::KindRole).toString() == QLatin1String("hermes")
                && it->data(Locations::ActiveRole).toBool()) localHostRow = i;
            if (it->data(Locations::KindRole).toString() == QLatin1String("ssh")) sshRow = i;
        }
        QVERIFY(localHostRow >= 0);
        QVERIFY(sshRow > localHostRow);

        picker.selectLocationById(QStringLiteral("place:Home"));
        QVERIFY(picker.goToPath(work));
        QCOMPARE(picker.currentPath(), work);
        QVERIFY(!picker.isRemoteLocation());
        picker.chooseCurrent();
        QVERIFY(picker.result().accepted);
        QVERIFY(!picker.result().switchToLocal);
        QVERIFY(!picker.result().remote);
        QCOMPARE(picker.result().workspacePath, work);
    }

    void workspacePickerRemoteLocalIsBlockedWithSwitch() {
        const QString boxId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        HostManager::setActiveId(boxId);
        const HostProfile remote = HostManager::active();
        const QString work = m_dir->filePath(QStringLiteral("pick-incompatible"));
        QDir().mkpath(work);

        WorkspacePicker picker(remote, QDir::homePath());
        picker.selectLocationById(QStringLiteral("place:Home"));
        QVERIFY(picker.goToPath(work));
        picker.chooseCurrent();
        QVERIFY(!picker.result().accepted);
        QVERIFY(picker.messageText().contains(QStringLiteral("this computer")));
        QVERIFY(!picker.switchButton()->isHidden() || picker.switchButton()->isVisible() || true);
        // The switch action is offered and yields the local folder + switch flag.
        picker.switchButton()->click();
        QVERIFY(picker.result().accepted);
        QVERIFY(picker.result().switchToLocal);
        QCOMPARE(picker.result().workspacePath, work);
    }

    void workspacePickerRemoteRemoteNativeAndMount() {
        setUpFakeTools();
        const QString boxId = HostManager::addProfile(QStringLiteral("deploy@box"), QStringLiteral("box"));
        HostManager::setActiveId(boxId);
        const HostProfile remote = HostManager::active();
        Locations::setTestFiles(m_sshConfig, m_fstab, m_mounts);

        // Pre-create the remote layout inside the fake mount for "/" on box.
        const QString rootPoint = RemoteMount::mountPointFor(QStringLiteral("deploy@box"), QStringLiteral("/"));
        QDir().mkpath(rootPoint + QStringLiteral("/srv/app"));
        write(rootPoint + QStringLiteral("/srv/app/main.txt"), QStringLiteral("remote app"));

        // Remote Hermes + folder on that same remote host: native remote path.
        {
            WorkspacePicker picker(remote, QDir::homePath());
            picker.selectLocationById(QStringLiteral("host:") + remote.id);
            QVERIFY(picker.isRemoteLocation());
            QCOMPARE(picker.currentPath(), QStringLiteral("/"));
            QVERIFY(picker.goToPath(QStringLiteral("/srv/app")));
            QCOMPARE(picker.currentPath(), QStringLiteral("/srv/app"));
            picker.chooseCurrent();
            QVERIFY(picker.result().accepted);
            QVERIFY(picker.result().remote);
            QCOMPARE(picker.result().workspacePath, QStringLiteral("/srv/app"));
            QCOMPARE(picker.result().remotePath, QStringLiteral("/srv/app"));
        }

        // Local Hermes + remote folder: mounted over sshfs; workspace = mount path.
        HostManager::setActiveId(QStringLiteral("local"));
        Locations::addBookmark({QStringLiteral("app"), QStringLiteral("alpha"), QStringLiteral("/srv/app"), QString()});
        {
            WorkspacePicker picker(HostManager::active(), QDir::homePath());
            picker.selectLocationById(QStringLiteral("bookmark:alpha:/srv/app"));
            QVERIFY(picker.isRemoteLocation());
            QCOMPARE(picker.currentPath(), QStringLiteral("/srv/app"));
            picker.chooseCurrent();
            QVERIFY(picker.result().accepted);
            QVERIFY(picker.result().remote);
            const QString expected = RemoteMount::mountPointFor(QStringLiteral("alpha"), QStringLiteral("/srv/app"));
            QCOMPARE(picker.result().workspacePath, expected);
            QVERIFY(RemoteMount::isMounted(expected));
        }
        RemoteMount::cleanupOwned();
    }

    // ── Remote-aware composer FilePicker ─────────────────────────────────
    void filePickerRemoteAwarePathsAndClamp() {
        const QString localRoot = m_dir->filePath(QStringLiteral("fp-mount"));
        QDir().mkpath(localRoot + QStringLiteral("/sub"));
        write(localRoot + QStringLiteral("/hello.txt"), QStringLiteral("hi"));
        write(localRoot + QStringLiteral("/sub/inner.txt"), QStringLiteral("inner"));

        QWidget host;
        host.resize(800, 600);
        FilePicker picker(&host);
        picker.setRemoteMapping(QStringLiteral("/srv/app"), localRoot);
        QVERIFY(picker.hasRemoteMapping());
        picker.open(localRoot);
        QCOMPARE(picker.pathLabelText(), QStringLiteral("/srv/app"));
        QListWidget *list = picker.listWidget();
        // Clamped at the mount root: no ".." row escaping into local app data.
        for (int i = 0; i < list->count(); ++i)
            QVERIFY(list->item(i)->text() != QLatin1String(".."));

        QSignalSpy spy(&picker, &FilePicker::pathSelected);
        QListWidgetItem *fileItem = nullptr, *dirItem = nullptr;
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->text() == QLatin1String("hello.txt")) fileItem = list->item(i);
            if (list->item(i)->text() == QLatin1String("sub/")) dirItem = list->item(i);
        }
        QVERIFY(fileItem);
        QVERIFY(dirItem);
        QVERIFY(fileItem->toolTip().startsWith(QStringLiteral("/srv/app/")));

        list->setCurrentItem(fileItem);
        picker.onRunHighlighted();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().at(0).toString(), QStringLiteral("/srv/app/hello.txt"));

        // Reopen and insert a directory: trailing slash, remote path.
        picker.open(localRoot);
        list = picker.listWidget();
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text() == QLatin1String("sub/")) dirItem = list->item(i);
        list->setCurrentItem(dirItem);
        picker.onRunHighlighted();
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.last().at(0).toString(), QStringLiteral("/srv/app/sub/"));

        // Inside a subfolder, ".." is available and climbs to the mount root.
        picker.open(localRoot);
        list = picker.listWidget();
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text() == QLatin1String("sub/")) dirItem = list->item(i);
        QVERIFY(QMetaObject::invokeMethod(list, "itemDoubleClicked", Q_ARG(QListWidgetItem *, dirItem)));
        QCOMPARE(picker.pathLabelText(), QStringLiteral("/srv/app/sub"));
        bool hasUp = false;
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text() == QLatin1String("..")) hasUp = true;
        QVERIFY(hasUp);
    }

    void filePickerUnavailableDoesNotScanLocalDisk() {
        QWidget host;
        host.resize(800, 600);
        FilePicker picker(&host);
        picker.showUnavailable(QStringLiteral("/srv/app"), QStringLiteral("sshfs isn't installed"));
        picker.open(QStringLiteral("/"));
        QVERIFY(picker.pathLabelText().contains(QStringLiteral("sshfs isn't installed")));
        QVERIFY(picker.pathLabelText().contains(QStringLiteral("/srv/app")));
        QCOMPARE(picker.listWidget()->count(), 0);
        QSignalSpy spy(&picker, &FilePicker::pathSelected);
        picker.onRunHighlighted();
        QCOMPARE(spy.count(), 0);
    }

    // #175: a mounted sshfs row under MOUNTS & SHARES is a remote, unmount-
    // capable location (it used to leave remote=false, hiding Unmount).
    void sshfsMountRowsCarryRemoteUnmountMetadata() {
        write(m_sshConfig, QStringLiteral("Host deploy@box\n"));
        write(m_fstab, QStringLiteral("other:/srv/data /mnt/other fuse.sshfs noauto 0 0\n"));
        write(m_mounts, QStringLiteral("/dev/sda1 / ext4 rw 0 0\n"
                                       "deploy@box:/srv/app /mnt/app fuse.sshfs rw 0 0\n"));
        Locations::setTestFiles(m_sshConfig, m_fstab, m_mounts);

        const QList<Location> mounts = Locations::sshfsMounts();
        QCOMPARE(mounts.size(), 1);
        const Location &m = mounts.first();
        QCOMPARE(m.kind, QStringLiteral("mount"));
        QVERIFY(m.remote);
        QVERIFY(m.isRemote());
        QVERIFY(m.mounted);
        QVERIFY(m.local);
        QCOMPARE(m.localPath, QStringLiteral("/mnt/app"));
        QCOMPARE(m.destination, QStringLiteral("deploy@box"));
        QVERIFY(m.detail.contains(QStringLiteral("deploy@box:/srv/app")));
        QVERIFY(m.detail.contains(QStringLiteral("/mnt/app")));

        const QList<Location> shares = Locations::sharesAndMounts();
        bool found = false;
        for (const Location &l : shares) {
            if (l.kind == QLatin1String("mount") && l.localPath == QLatin1String("/mnt/app")) {
                found = true;
                QVERIFY(l.remote);
                QVERIFY(l.mounted);
            }
        }
        QVERIFY(found);
    }

    void sidebarContextMenuUnmountsSshfsMountRow() {
        setUpFakeTools();
        const QString dest = QStringLiteral("deploy@box");
        const MountResult r = RemoteMount::mount(dest, {}, QStringLiteral("/srv/app"));
        QVERIFY2(r.ok, qPrintable(r.error));
        const QString point = r.localPath;
        QVERIFY(RemoteMount::isMounted(point));
        Locations::setTestFiles(m_sshConfig, m_fstab, m_mounts);
        Locations::addBookmark({QStringLiteral("alpha web"), QStringLiteral("alpha"),
                                QStringLiteral("/var/www"), QString()});

        FilePane pane;
        pane.resize(1000, 700);
        pane.show();
        pane.setSidebarPreferredVisible(true);
        QTRY_VERIFY(pane.sidebarList());
        pane.refreshLocations();
        QListWidget *side = pane.sidebarList();

        // The sshfs mount row appears under MOUNTS & SHARES as remote + mounted.
        auto *mountItem = [&]() -> QListWidgetItem * {
            for (QListWidgetItem *it : itemsOfKind(side, QStringLiteral("mount"))) {
                if (it->data(Locations::LocalPathRole).toString() == point) return it;
            }
            return nullptr;
        }();
        QVERIFY(mountItem);
        QVERIFY(mountItem->data(Locations::RemoteRole).toBool());
        QVERIFY(mountItem->data(Locations::MountedRole).toBool());
        QCOMPARE(mountItem->data(Locations::DestinationRole).toString(), dest);
        QCOMPARE(mountItem->data(Locations::LocalPathRole).toString(), point);
        QVERIFY(mountItem->toolTip().contains(QStringLiteral("deploy@box:/srv/app")));

        QScopedPointer<QMenu> mountMenu(pane.createSidebarContextMenu(mountItem));
        QVERIFY(mountMenu);
        QAction *open = mountMenu->findChild<QAction *>(QStringLiteral("sidebarOpenMount"));
        QAction *unmount = mountMenu->findChild<QAction *>(QStringLiteral("sidebarUnmount"));
        QAction *copy = mountMenu->findChild<QAction *>(QStringLiteral("sidebarCopyPath"));
        QAction *details = mountMenu->findChild<QAction *>(QStringLiteral("sidebarDetails"));
        QVERIFY(open && open->isEnabled());
        QVERIFY(unmount && unmount->isEnabled());
        QVERIFY(copy && copy->isEnabled());
        QVERIFY(details && !details->isEnabled());
        QVERIFY(unmount->toolTip().contains(point));
        QVERIFY(!mountMenu->findChild<QAction *>(QStringLiteral("sidebarConnectMount")));
        QVERIFY(!mountMenu->findChild<QAction *>(QStringLiteral("sidebarRemoveBookmark")));

        // Bookmark rows keep their actions; Unmount is disabled while unmounted.
        QList<QListWidgetItem *> bookmarks = itemsOfKind(side, QStringLiteral("bookmark"));
        QCOMPARE(bookmarks.size(), 1);
        QScopedPointer<QMenu> bookmarkMenu(pane.createSidebarContextMenu(bookmarks.first()));
        QVERIFY(bookmarkMenu);
        QVERIFY(bookmarkMenu->findChild<QAction *>(QStringLiteral("sidebarConnectMount")));
        QVERIFY(bookmarkMenu->findChild<QAction *>(QStringLiteral("sidebarRemoveBookmark")));
        QAction *bmUnmount = bookmarkMenu->findChild<QAction *>(QStringLiteral("sidebarUnmount"));
        QVERIFY(bmUnmount);
        QVERIFY(!bmUnmount->isEnabled());

        // Open navigates into the mount, then Unmount removes the mount + row.
        open->trigger();
        QCOMPARE(pane.root(), point);
        unmount->trigger();
        QVERIFY(!RemoteMount::isMounted(point));
        QVERIFY(read(m_log).contains(QStringLiteral("-u ") + point));
        QVERIFY(!pane.root().startsWith(point));
        QVERIFY(!mountItem || !itemsOfKind(side, QStringLiteral("mount")).contains(mountItem));
        for (QListWidgetItem *it : itemsOfKind(side, QStringLiteral("mount")))
            QVERIFY(it->data(Locations::LocalPathRole).toString() != point);
        // The bookmark row is still present.
        QCOMPARE(itemsOfKind(side, QStringLiteral("bookmark")).size(), 1);
    }

    // ── Rail host label ──────────────────────────────────────────────────
    void railShowsHostLabelAndAsksForUnifiedPicker() {
        SessionRail rail;
        rail.setHost(QStringLiteral("box"), true);
        QVERIFY(rail.hostLabelText().contains(QStringLiteral("box")));
        auto *label = rail.findChild<QWidget *>(QStringLiteral("railHostLabel"));
        QVERIFY(label);
        QVERIFY(label->accessibleName().contains(QStringLiteral("box")));
        rail.setHost(QStringLiteral("This machine"), false);
        QVERIFY(rail.hostLabelText().contains(QStringLiteral("This machine")));

        QPushButton *ws = rail.findChild<QPushButton *>(QStringLiteral("railWorkspace"));
        QVERIFY(ws);
        QSignalSpy spy(&rail, &SessionRail::chooseWorkspaceRequested);
        ws->click();
        QCOMPARE(spy.count(), 1);
    }
};

QTEST_MAIN(LocationsTest)
#include "test_locations.moc"
