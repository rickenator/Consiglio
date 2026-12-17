// The files panel: the poller/signature logic that makes a listing honest over
// a network mount, and the panel itself (listing, filter, preview).
#include "filepane.h"
#include "filescanner.h"
#include "remotemount.h"
#include "theme.h"
#include "uiutil.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QListView>
#include <QPlainTextEdit>
#include <QTemporaryDir>
#include <QtTest>

class FileScannerTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        Theme::instance().setMode(Theme::Mode::Dark);
        m_dir.reset(new QTemporaryDir);
        QVERIFY(m_dir->isValid());
        QDir(m_dir->path()).mkpath(QStringLiteral("sub"));
        write(QStringLiteral("a.txt"), "first");
        write(QStringLiteral("b.png"), "not-really-a-png");
        write(QStringLiteral(".hidden"), "secret");
    }

    // Folders first, then files, each case-insensitively alphabetical; hidden
    // entries only when asked for.
    void listingIsOrderedAndHidesDotfiles() {
        DirectoryScanner scanner;
        scanner.setRoot(m_dir->path());
        const auto names = [&]() {
            QStringList out;
            for (const FileEntry &e : scanner.entries()) out << (e.isDir ? e.name + "/" : e.name);
            return out;
        }();
        QCOMPARE(names.join('|'), QString("sub/|a.txt|b.png"));

        scanner.setShowHidden(true);
        QVERIFY([&]() {
            for (const FileEntry &e : scanner.entries()) if (e.name == ".hidden") return true;
            return false;
        }());
    }

    void kindsAreClassified() {
        QCOMPARE(DirectoryScanner::kindOf("sub", true), QString("folder"));
        QCOMPARE(DirectoryScanner::kindOf("x.png", false), QString("image"));
        QCOMPARE(DirectoryScanner::kindOf("x.md", false), QString("text"));
        QCOMPARE(DirectoryScanner::kindOf("x.bin", false), QString("binary"));
    }

    // The point of the poller: a file that appears without an inotify event
    // still reaches the view, and an unchanged directory says nothing.
    void pollingPublishesOnlyOnChange() {
        DirectoryScanner scanner;
        QSignalSpy changes(&scanner, &DirectoryScanner::changed);
        scanner.setRoot(m_dir->path());
        const int initial = changes.count();      // one publish on setRoot
        QVERIFY(initial >= 1);

        scanner.refreshNow();                     // nothing changed
        QCOMPARE(changes.count(), initial);

        write(QStringLiteral("c.md"), "new file");
        scanner.refreshNow();
        QVERIFY(changes.count() > initial);

        scanner.refreshNow();                     // and quiet again
        const int afterChange = changes.count();
        scanner.refreshNow();
        QCOMPARE(changes.count(), afterChange);
    }

    void aMissingRootIsReportedNotCrashed() {
        DirectoryScanner scanner;
        scanner.setRoot(m_dir->filePath(QStringLiteral("nope")));
        QVERIFY(!scanner.error().isEmpty());
        QVERIFY(scanner.entries().isEmpty());
    }

    void paneBrowsesAndPreviews() {
        FilePane pane;
        pane.resize(360, 700);
        pane.setRoot(m_dir->path());
        QCOMPARE(pane.root(), QString(m_dir->path()));
        QVERIFY(pane.listView()->model()->rowCount() >= 3);

        // Select the text file through the model, which is what a click does.
        auto *model = pane.listView()->model();
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex idx = model->index(row, 0);
            if (idx.data(FileListModel::NameRole).toString() == QLatin1String("a.txt")) {
                pane.listView()->setCurrentIndex(idx);
                break;
            }
        }
        QTRY_VERIFY(pane.previewText().contains("first"));

        // Binary files are shown as bytes, not as mojibake.
        pane.scanner()->refreshNow();
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex idx = model->index(row, 0);
            if (idx.data(FileListModel::NameRole).toString() == QLatin1String("b.png")) {
                pane.listView()->setCurrentIndex(idx);
                break;
            }
        }
        QTRY_VERIFY(pane.previewText().contains("binary"));
    }

    // #142: a selected file deleted outside the app clears the stale preview
    // on the next poll rather than leaving its old content on screen.
    void paneClearsPreviewWhenSelectedFileIsDeleted() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString doomed = dir.filePath(QStringLiteral("doomed.txt"));
        QFile f(doomed);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("stale preview content");
        f.close();
        QFile keep(dir.filePath(QStringLiteral("keep.txt")));
        QVERIFY(keep.open(QIODevice::WriteOnly));
        keep.write("other");
        keep.close();

        FilePane pane;
        pane.resize(360, 700);
        pane.setRoot(dir.path());
        auto *model = pane.listView()->model();
        bool selected = false;
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex idx = model->index(row, 0);
            if (idx.data(FileListModel::NameRole).toString() == QLatin1String("doomed.txt")) {
                pane.listView()->setCurrentIndex(idx);
                selected = true;
                break;
            }
        }
        QVERIFY(selected);
        QTRY_VERIFY(pane.previewText().contains(QStringLiteral("stale preview content")));
        auto *titleLabel = pane.findChild<QLabel *>(QStringLiteral("filePreviewTitle"));
        QVERIFY(titleLabel);
        auto *title = qobject_cast<ui::ElidedLabel *>(titleLabel);
        QVERIFY(title);
        QVERIFY(title->fullText().contains(QStringLiteral("doomed.txt")));
        QVERIFY(!title->text().isEmpty());

        // Delete externally, then let the existing poller run (what the 4 s
        // timer does).
        QVERIFY(QFile::remove(doomed));
        pane.scanner()->refreshNow();
        QTRY_VERIFY(pane.previewText().isEmpty());
        QVERIFY(!pane.previewText().contains(QStringLiteral("stale")));
        QVERIFY(title->fullText().isEmpty());
        QVERIFY(title->text().isEmpty());
        QCOMPARE(pane.listView()->currentIndex().isValid(), false);
        QVERIFY(pane.listView()->model()->rowCount() == 1);
    }

    // The remote half: the argv is explicit, and "is this really a mount?" is
    // answered by the mount table and nothing else.
    void sshfsArgvCarriesEveryOption() {
        RemoteMount::setMountBaseForTests(m_dir->path() + QStringLiteral("/mounts"));
        const QString point = RemoteMount::mountPointFor(QStringLiteral("deploy@box"));
        QVERIFY(QDir(point).path().startsWith(m_dir->path() + QStringLiteral("/mounts/")));
        QCOMPARE(QFileInfo(point).fileName().size(), 12);

        const QStringList argv = RemoteMount::sshfsArgv(QStringLiteral("deploy@box"),
                                                        {QStringLiteral("ConnectTimeout=10")},
                                                        QStringLiteral("/srv/app"), point);
        const QString joined = argv.join(QLatin1Char(' '));
        QVERIFY(joined.contains(QStringLiteral("BatchMode=yes")));
        QVERIFY(joined.contains(QStringLiteral("reconnect")));
        QVERIFY(joined.contains(QStringLiteral("ConnectTimeout=10")));
        QVERIFY(joined.contains(QStringLiteral("deploy@box:/srv/app")));
        // Daemonized (no -f): killing a foreground FUSE child leaves a stale mount.
        QVERIFY(!argv.contains(QStringLiteral("-f")));
        QCOMPARE(argv.last(), point);
        // Default remote path is the remote home, not the local one.
        QVERIFY(RemoteMount::sshfsArgv(QStringLiteral("h"), {}, QString(), point).join(' ')
                    .contains(QStringLiteral("h:/")));
    }

    void onlyTheMountTableMakesAPathRemote() {
        const QString mounts = m_dir->filePath(QStringLiteral("mtab"));
        QFile f(mounts);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("proc /proc proc rw 0 0\n"
                "deploy@box:/srv/app /home/rick/fake\\040space fuse.sshfs rw 0 0\n");
        f.close();
        RemoteMount::setMountsFileForTests(mounts);

        QVERIFY(RemoteMount::isMounted(QStringLiteral("/home/rick/fake space")));
        QVERIFY(!RemoteMount::isMounted(QStringLiteral("/home/rick/Projects")));
        QVERIFY(!RemoteMount::isMounted(QString()));
        // A directory that merely looks like a mount point is not one; this is
        // the check that keeps the pane from writing into a local folder.
        const QString plain = m_dir->filePath(QStringLiteral("plain"));
        QDir().mkpath(plain);
        QVERIFY(!RemoteMount::isMounted(plain));
        RemoteMount::setMountsFileForTests(QString());
    }

private:
    void write(const QString &name, const QString &contents) {
        QFile f(QDir(m_dir->path()).filePath(name));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(contents.toUtf8());
        f.close();
    }
    QScopedPointer<QTemporaryDir> m_dir;
};

QTEST_MAIN(FileScannerTest)
#include "test_filescanner.moc"
