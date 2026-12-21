// Inline media tests (#199): local image/video references in agent replies and
// tool output, ACP image content blocks, and replay retention.
#include "chatpane.h"
#include "media.h"
#include "theme.h"

#include <QApplication>
#include <QFile>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFragment>
#include <QtTest>

namespace {

bool writeDummyVideo(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write("00000018ftypmp42\0\0\0\0mp42isom", 28);
    f.close();
    return true;
}

bool hasInlineImageFragment(QTextDocument *doc, QString *name) {
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            if (f.charFormat().isImageFormat()) {
                if (name) *name = f.charFormat().toImageFormat().name();
                return true;
            }
        }
    }
    return false;
}

} // namespace

class MediaTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    QString m_png;
    QString m_video;

private slots:
    void initTestCase() {
        Theme::instance().setMode(Theme::Mode::Dark);
        m_png = m_dir.filePath(QStringLiteral("red.png"));
        QImage img(32, 24, QImage::Format_ARGB32);
        img.fill(QColor(208, 32, 32, 255));
        QVERIFY(img.save(m_png));
        m_video = m_dir.filePath(QStringLiteral("clip.mp4"));
        QVERIFY(writeDummyVideo(m_video));
    }

    void classifyAndResolve() {
        QCOMPARE(media::kindForPath(m_png), media::Kind::Image);
        QCOMPARE(media::kindForPath(m_video), media::Kind::Video);
        QCOMPARE(media::kindForPath(m_dir.filePath(QStringLiteral("missing.png"))), media::Kind::None);
        QCOMPARE(media::resolveLocalPath(m_png, QString()), m_png);
        QCOMPARE(media::resolveLocalPath(QUrl::fromLocalFile(m_png).toString(), QString()), m_png);
        QCOMPARE(media::resolveLocalPath(QStringLiteral("red.png"), m_dir.path()), m_png);
        QVERIFY(media::resolveLocalPath(QStringLiteral("https://example.com/a.png"), m_dir.path()).isEmpty());
        QVERIFY(media::resolveLocalPath(QStringLiteral("nope.png"), m_dir.path()).isEmpty());
    }

    void referencesFindsAndDedupes() {
        const QString text = QStringLiteral(
            "![red](%1)\n"
            "[clip](%2)\n"
            "`red.png` and again %1\n"
            "![missing](missing.png)\n"
            "![remote](https://example.com/x.png)\n")
            .arg(m_png, m_video);
        const QList<media::Item> refs = media::references(text, m_dir.path(), 8);
        QCOMPARE(refs.size(), 2);
        QCOMPARE(refs.at(0).path, m_png);
        QCOMPARE(refs.at(0).kind, media::Kind::Image);
        QCOMPARE(refs.at(1).path, m_video);
        QCOMPARE(refs.at(1).kind, media::Kind::Video);
        QStringList imgs = media::markdownImageSources(
            QStringLiteral("x ![alt](red.png) y ![b](%1 \"t\")").arg(m_png));
        QCOMPARE(imgs, (QStringList{QStringLiteral("red.png"), m_png}));
    }

    void markdownImageRendersInline() {
        ChatPane chat;
        chat.setMediaBaseDir(m_dir.path());
        chat.resize(760, 620);
        chat.show();
        chat.appendAgentReply(QStringLiteral("Here it is:\n\n![red tile](red.png)\n\ndone"));
        QTest::qWait(120);
        QCOMPARE(chat.blocks().size(), 1);
        ChatBlock *block = chat.blocks().last();
        auto *body = block->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QString src;
        QVERIFY2(hasInlineImageFragment(body->document(), &src), "markdown image fragment missing");
        QVERIFY(!src.isEmpty());
        const QVariant res = body->document()->resource(QTextDocument::ImageResource, QUrl(src));
        QVERIFY2(res.isValid(), qPrintable("no image resource for " + src));
        const QImage loaded = res.value<QImage>();
        QVERIFY(!loaded.isNull());
        QVERIFY(loaded.width() <= 720);
        QCOMPARE(block->mediaCount(), 0);   // inline embed, not a duplicate media strip tile
    }

    void videoReferenceRendersCard() {
        ChatPane chat;
        chat.setMediaBaseDir(m_dir.path());
        chat.resize(760, 620);
        chat.show();
        chat.appendAgentReply(QStringLiteral("Video saved to %1").arg(m_video));
        QTest::qWait(80);
        ChatBlock *block = chat.blocks().last();
        QCOMPARE(block->mediaCount(), 1);
        MediaView *view = block->mediaViews().last();
        QCOMPARE(view->kind(), media::Kind::Video);
        QCOMPARE(view->sourcePath(), m_video);
        QVERIFY(view->objectName() == QStringLiteral("mediaVideo")
                || view->objectName() == QStringLiteral("mediaFallback"));
    }

    void toolOutputShowsMediaWhenExpanded() {
        ChatPane chat;
        chat.setMediaBaseDir(m_dir.path());
        chat.resize(760, 620);
        chat.show();
        chat.addToolCall(QStringLiteral("tc-media"), QStringLiteral("screenshot tool"), QStringLiteral("execute"));
        chat.updateToolCall(QStringLiteral("tc-media"), QStringLiteral("completed"),
                            QStringLiteral("Saved screenshot to %1").arg(m_png));
        QTest::qWait(80);
        QCOMPARE(chat.blocks().size(), 1);
        ChatBlock *block = chat.blocks().last();
        QCOMPARE(block->mediaCount(), 1);
        QCOMPARE(block->mediaViews().last()->kind(), media::Kind::Image);
        block->setExpanded(true);
        QWidget *strip = block->findChild<QWidget *>(QStringLiteral("mediaStrip"));
        QVERIFY(strip);
        QVERIFY(strip->isVisible());
    }

    void acpImageBytesDecodeAndAttach() {
        QFile f(m_png);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray bytes = f.readAll();
        f.close();
        const QImage decoded = media::decodeImageBytes(bytes, 1600);
        QVERIFY(!decoded.isNull());
        QCOMPARE(decoded.width(), 32);
        QVERIFY(media::decodeImageBytes(QByteArrayLiteral("not an image")).isNull());

        ChatPane chat;
        chat.resize(760, 620);
        chat.show();
        chat.appendAgentChunk(QStringLiteral("Look at this:"));
        chat.appendAgentImage(bytes, QStringLiteral("image/png"));
        chat.finalizeTurn();
        QTest::qWait(80);
        bool found = false;
        for (ChatBlock *b : chat.blocks())
            if (b->kind() == ChatBlock::Agent && b->mediaCount() == 1) found = true;
        QVERIFY(found);
    }

    void replayRetainsAgentAndToolImages() {
        QFile f(m_png);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray bytes = f.readAll();
        f.close();
        ChatPane chat;
        chat.resize(760, 620);
        chat.show();
        chat.beginRestoreReplay();
        chat.appendRestoreReplayUserChunk(QStringLiteral("show me"));
        chat.appendRestoreReplayAgentChunk(QStringLiteral("Here:"));
        chat.appendRestoreReplayAgentImage(bytes, QStringLiteral("image/png"));
        chat.appendRestoreReplayToolCallStarted(QStringLiteral("tc-r"), QStringLiteral("render"), QStringLiteral("execute"));
        chat.appendRestoreReplayToolCallUpdated(QStringLiteral("tc-r"), QStringLiteral("completed"),
                                                QStringLiteral("done"));
        chat.appendRestoreReplayToolImage(QStringLiteral("tc-r"), bytes, QStringLiteral("image/png"));
        chat.finishRestoreReplay();
        QTest::qWait(80);
        int agentMedia = 0, toolMedia = 0;
        for (ChatBlock *b : chat.blocks()) {
            if (b->kind() == ChatBlock::Agent) agentMedia += b->mediaCount();
            if (b->kind() == ChatBlock::Tool) toolMedia += b->mediaCount();
        }
        QCOMPARE(agentMedia, 1);
        QCOMPARE(toolMedia, 1);
    }
};

int main(int argc, char **argv) {
    QTemporaryDir config;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("AnivizaTest"));
    app.setApplicationName(QStringLiteral("ConsiglioMediaTest"));
    MediaTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_media.moc"
