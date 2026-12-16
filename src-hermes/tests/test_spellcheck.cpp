// Offline composer spell check tests (#158): dictionary/suggestions, skipping
// URL/path/code/command tokens, composer squiggles, context menu actions and
// personal-dictionary persistence across ChatPane/QSettings.
#include "chatpane.h"
#include "spellcheck.h"
#include "theme.h"

#include <QAction>
#include <QApplication>
#include <QFile>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <QtTest>

namespace {

QStringList flaggedWords(QPlainTextEdit *input, SpellHighlighter *highlighter) {
    QStringList out;
    const QTextDocument *doc = input->document();
    for (int i = 0; i < doc->blockCount(); ++i) {
        const QTextBlock block = doc->findBlockByNumber(i);
        const QString text = block.text();
        for (const auto &range : highlighter->flaggedRanges(i)) {
            out << text.mid(range.first, range.second);
        }
    }
    return out;
}

bool hasWaveUnderlineWithColor(QPlainTextEdit *input, const QColor &color) {
    const QTextBlock block = input->document()->firstBlock();
    if (!block.isValid() || !block.layout()) return false;
    for (const QTextLayout::FormatRange &r : block.layout()->formats()) {
        if (r.format.underlineStyle() == QTextCharFormat::WaveUnderline
            && r.format.underlineColor() == color)
            return true;
    }
    return false;
}

QAction *actionWithData(QMenu *menu, const QString &data) {
    for (QAction *a : menu->actions())
        if (a->data().toString() == data) return a;
    return nullptr;
}

QAction *suggestionAction(QMenu *menu, const QString &text) {
    for (QAction *a : menu->actions())
        if (a->data().toString() == QStringLiteral("suggestion") && a->text() == text) return a;
    return nullptr;
}

QPoint wordViewportPoint(ChatPane *chat, int position) {
    auto *input = chat->findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
    if (!input) return {};
    input->resize(400, 120);
    QTextCursor c(input->document());
    c.setPosition(position);
    const QRect r = input->cursorRect(c);
    return r.center();
}

} // namespace

class SpellCheckTest : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    QString m_dictPath;

    void writeFixture() {
        m_dictPath = m_dir.filePath(QStringLiteral("dict.txt"));
        QFile f(m_dictPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QStringLiteral(
                    "hello\nworld\nthe\nquick\nbrown\nfox\njumps\nover\nlazy\ndog\n"
                    "project\nreceive\nseparate\nconfig\ncolor\nvalue\nname\nfoo\nbar\nbaz\n"
                    "hermes\nconsiglio\nthis\nis\ntext\nwith\nsome\nwords\n")
                    .toUtf8());
        f.close();
    }

private slots:
    void initTestCase() {
        Theme::instance().setMode(Theme::Mode::Dark);
        writeFixture();
        qputenv("CONSIGLIO_SPELL_DICT", m_dictPath.toUtf8());
    }

    void cleanupTestCase() {
        qunsetenv("CONSIGLIO_SPELL_DICT");
    }

    void init() {
        QSettings().remove(QStringLiteral("spellcheck"));
    }

    void dictionaryAndMisspelled() {
        SpellChecker checker;
        QCOMPARE(checker.dictionarySource(), m_dictPath);
        QVERIFY(checker.isKnown(QStringLiteral("hello")));
        QVERIFY(checker.isKnown(QStringLiteral("Hello")));
        QVERIFY(checker.isKnown(QStringLiteral("HELLO")));
        QVERIFY(checker.isMisspelled(QStringLiteral("helo")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("hello")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("a")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("te")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("don't")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("https://example.com")));
    }

    void suggestionsOrderedAndCaseAware() {
        SpellChecker checker;
        const QStringList helo = checker.suggestions(QStringLiteral("helo"), 5);
        QVERIFY(!helo.isEmpty());
        QCOMPARE(helo.first(), QStringLiteral("hello"));
        QVERIFY(checker.suggestions(QStringLiteral("wrold"), 5).first() == QStringLiteral("world"));
        QVERIFY(checker.suggestions(QStringLiteral("recieve"), 5).first() == QStringLiteral("receive"));
        QVERIFY(checker.suggestions(QStringLiteral("teh"), 5).first() == QStringLiteral("the"));
        QVERIFY(checker.suggestions(QStringLiteral("qick"), 5).first() == QStringLiteral("quick"));
        QCOMPARE(checker.suggestions(QStringLiteral("Helo"), 5).first(), QStringLiteral("Hello"));
        QCOMPARE(checker.suggestions(QStringLiteral("HELO"), 5).first(), QStringLiteral("HELLO"));
        QVERIFY(checker.suggestions(QStringLiteral("helo"), 1).size() == 1);
        QVERIFY(checker.suggestions(QStringLiteral("zzzzqqqx"), 5).isEmpty());
    }

    void ignoreAndPersonalWordsPersist() {
        SpellChecker checker;
        checker.ignoreWord(QStringLiteral("helo"));
        QVERIFY(checker.isIgnored(QStringLiteral("helo")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("helo")));
        // Ignore is session-scoped, not persisted.
        SpellChecker second;
        QVERIFY(!second.isIgnored(QStringLiteral("helo")));
        QVERIFY(second.isMisspelled(QStringLiteral("helo")));

        checker.addWord(QStringLiteral("Helo"));
        QVERIFY(checker.isKnown(QStringLiteral("helo")));
        QVERIFY(!checker.isMisspelled(QStringLiteral("helo")));
        const QStringList stored = QSettings().value(QStringLiteral("spellcheck/personal")).toStringList();
        QVERIFY(stored.contains(QStringLiteral("helo")));
        QVERIFY(checker.personalWords().contains(QStringLiteral("helo")));
        // A brand new SpellChecker loads the personal word from QSettings.
        SpellChecker third;
        QVERIFY(third.isKnown(QStringLiteral("helo")));
        QVERIFY(!third.isMisspelled(QStringLiteral("helo")));
        QVERIFY(third.personalWords().contains(QStringLiteral("helo")));
    }

    void skipsUrlsPathsCommandsCodeAndIdentifiers() {
        const QString line = QStringLiteral(
            "helo https://example.com http://x.y wrold user@example.com /usr/bin/foo ./rel "
            "/help foo_bar x123 `helo` (wrold), te a quick. C:\\Users\\me 1234");
        const auto words = SpellChecker::checkableWords(line);
        QStringList got;
        for (const auto &w : words) got << w.word;
        QCOMPARE(got, (QStringList{QStringLiteral("helo"), QStringLiteral("wrold"),
                                   QStringLiteral("wrold"), QStringLiteral("quick")}));
        // Inline code spans are ignored entirely.
        const auto codeWords = SpellChecker::checkableWords(
            QStringLiteral("`helo wrold` hello"));
        QStringList codeGot;
        for (const auto &w : codeWords) codeGot << w.word;
        QCOMPARE(codeGot, (QStringList{QStringLiteral("hello")}));
        // Position lookup finds the word under the cursor.
        const auto at = SpellChecker::wordAt(QStringLiteral("hello wrold"), 7);
        QCOMPARE(at.word, QStringLiteral("wrold"));
        QCOMPARE(at.start, 6);
    }

    void composerUnderlinesAndClears() {
        ChatPane chat;
        chat.resize(700, 500);
        chat.show();
        auto *input = chat.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        SpellHighlighter *hl = chat.spellHighlighter();
        QVERIFY(hl);
        QVERIFY(chat.spellChecker());

        const QString text = QStringLiteral(
            "helo wrold hello https://example.com /help foo_bar 1234 `helo` te quick");
        chat.setComposerText(text);
        QTRY_COMPARE(flaggedWords(input, hl), (QStringList{QStringLiteral("helo"), QStringLiteral("wrold")}));
        // Checking never alters the composer text.
        QCOMPARE(chat.composerText(), text);
        // Underline uses the theme danger colour.
        QVERIFY(hasWaveUnderlineWithColor(input, Theme::instance().tokens().danger));

        // Correcting the word clears the underline.
        chat.setComposerText(QStringLiteral("hello"));
        QTRY_VERIFY(flaggedWords(input, hl).isEmpty());
        chat.setComposerText(QStringLiteral("helo"));
        QTRY_COMPARE(flaggedWords(input, hl), QStringList{QStringLiteral("helo")});
        chat.setComposerText(QStringLiteral("hello"));
        QTRY_VERIFY(flaggedWords(input, hl).isEmpty());

        // Fenced code blocks in the composer are skipped across blocks.
        chat.setComposerText(QStringLiteral("helo\n```python\nwrold\n```\nquick"));
        QTRY_COMPARE(flaggedWords(input, hl), QStringList{QStringLiteral("helo")});
        chat.hide();
    }

    void contextMenuSuggestionsIgnoreAddToggle() {
        // Suggestions replace the misspelled word.
        ChatPane chat;
        chat.resize(700, 500);
        chat.show();
        auto *input = chat.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        chat.setComposerText(QStringLiteral("helo"));
        QTRY_COMPARE(flaggedWords(input, chat.spellHighlighter()), QStringList{QStringLiteral("helo")});
        QMenu *menu = chat.composerContextMenu(wordViewportPoint(&chat, 1), &chat);
        QVERIFY(menu);
        QAction *suggest = suggestionAction(menu, QStringLiteral("hello"));
        QVERIFY2(suggest, "expected a 'hello' suggestion in the composer menu");
        QVERIFY(actionWithData(menu, QStringLiteral("ignore")));
        QVERIFY(actionWithData(menu, QStringLiteral("add")));
        QAction *toggle = actionWithData(menu, QStringLiteral("toggle"));
        QVERIFY(toggle);
        QVERIFY(toggle->isCheckable());
        QVERIFY(toggle->isChecked());
        QVERIFY(!suggest->toolTip().isEmpty());
        suggest->trigger();
        QTRY_COMPARE(chat.composerText(), QStringLiteral("hello"));
        QTRY_VERIFY(flaggedWords(input, chat.spellHighlighter()).isEmpty());
        delete menu;

        // Ignore silences the word for this pane/session without editing text.
        chat.setComposerText(QStringLiteral("wrold"));
        QTRY_COMPARE(flaggedWords(input, chat.spellHighlighter()), QStringList{QStringLiteral("wrold")});
        menu = chat.composerContextMenu(wordViewportPoint(&chat, 1), &chat);
        QAction *ignore = actionWithData(menu, QStringLiteral("ignore"));
        QVERIFY(ignore);
        ignore->trigger();
        QTRY_VERIFY(flaggedWords(input, chat.spellHighlighter()).isEmpty());
        QCOMPARE(chat.composerText(), QStringLiteral("wrold"));
        QVERIFY(chat.spellChecker()->isIgnored(QStringLiteral("wrold")));
        delete menu;

        // Ignore is per-session: a fresh pane flags the word again.
        {
            ChatPane fresh;
            fresh.resize(700, 500);
            fresh.show();
            auto *in2 = fresh.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
            QVERIFY(in2);
            fresh.setComposerText(QStringLiteral("wrold"));
            QTRY_COMPARE(flaggedWords(in2, fresh.spellHighlighter()), QStringList{QStringLiteral("wrold")});
            fresh.hide();
        }

        // Add to dictionary clears the squiggle and persists for new panes.
        chat.setComposerText(QStringLiteral("recieve"));
        QTRY_COMPARE(flaggedWords(input, chat.spellHighlighter()), QStringList{QStringLiteral("recieve")});
        menu = chat.composerContextMenu(wordViewportPoint(&chat, 1), &chat);
        QAction *add = actionWithData(menu, QStringLiteral("add"));
        QVERIFY(add);
        QVERIFY(add->text().contains(QStringLiteral("recieve")));
        add->trigger();
        QTRY_VERIFY(flaggedWords(input, chat.spellHighlighter()).isEmpty());
        QCOMPARE(chat.composerText(), QStringLiteral("recieve"));
        QVERIFY(QSettings().value(QStringLiteral("spellcheck/personal")).toStringList()
                    .contains(QStringLiteral("recieve")));
        delete menu;
        {
            ChatPane fresh;
            fresh.resize(700, 500);
            fresh.show();
            auto *in2 = fresh.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
            QVERIFY(in2);
            fresh.setComposerText(QStringLiteral("recieve"));
            QTRY_VERIFY(flaggedWords(in2, fresh.spellHighlighter()).isEmpty());
            QVERIFY(fresh.spellChecker()->isKnown(QStringLiteral("recieve")));
            fresh.hide();
        }

        // Check Spelling toggle disables squiggles and persists the preference.
        chat.setComposerText(QStringLiteral("helo"));
        QTRY_COMPARE(flaggedWords(input, chat.spellHighlighter()), QStringList{QStringLiteral("helo")});
        menu = chat.composerContextMenu(wordViewportPoint(&chat, 1), &chat);
        toggle = actionWithData(menu, QStringLiteral("toggle"));
        QVERIFY(toggle);
        toggle->trigger(); // uncheck
        QTRY_VERIFY(flaggedWords(input, chat.spellHighlighter()).isEmpty());
        QCOMPARE(QSettings().value(QStringLiteral("spellcheck/enabled")).toBool(), false);
        delete menu;
        {
            ChatPane fresh;
            fresh.resize(700, 500);
            fresh.show();
            auto *in2 = fresh.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
            QVERIFY(in2);
            fresh.setComposerText(QStringLiteral("helo"));
            QTest::qWait(60);
            QVERIFY(flaggedWords(in2, fresh.spellHighlighter()).isEmpty());
            QVERIFY(!fresh.spellChecker()->isEnabled());
            fresh.hide();
        }
        chat.spellChecker()->setEnabled(true);
        chat.spellHighlighter()->setEnabled(true);
        chat.spellHighlighter()->refresh();
        QTRY_COMPARE(flaggedWords(input, chat.spellHighlighter()), QStringList{QStringLiteral("helo")});
        chat.hide();
    }

    void themeChangeUpdatesUnderlineColor() {
        ChatPane chat;
        chat.resize(700, 500);
        chat.show();
        auto *input = chat.findChild<QPlainTextEdit *>(QStringLiteral("composerInput"));
        QVERIFY(input);
        Theme::instance().setMode(Theme::Mode::Dark);
        chat.setComposerText(QStringLiteral("helo"));
        QTRY_VERIFY(hasWaveUnderlineWithColor(input, Theme::tokensFor(true).danger));
        Theme::instance().setMode(Theme::Mode::Light);
        QTRY_VERIFY(hasWaveUnderlineWithColor(input, Theme::tokensFor(false).danger));
        Theme::instance().setMode(Theme::Mode::Dark);
        chat.hide();
    }
};

int main(int argc, char **argv) {
    QTemporaryDir config;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("AnivizaTest"));
    app.setApplicationName(QStringLiteral("ConsiglioSpellCheckTest"));
    SpellCheckTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_spellcheck.moc"
