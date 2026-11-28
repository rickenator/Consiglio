// The files panel: the poller/signature logic that makes a listing honest over
// a network mount, and the panel itself (listing, filter, preview).
#include "filepane.h"
#include "filescanner.h"
#include "theme.h"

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
