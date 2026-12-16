// Unit + rendered-fragment tests for syntax highlighting (#159).
#include "chatpane.h"
#include "spellcheck.h"
#include "syntax.h"
#include "theme.h"

#include <QApplication>
#include <QClipboard>
#include <QPushButton>
#include <QSettings>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextTable>
#include <QTemporaryDir>
#include <QtTest>

namespace {

double relativeLuminance(const QColor &c) {
    auto channel = [](int v) {
        const double s = v / 255.0;
        return s <= 0.03928 ? s / 12.92 : qPow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(c.red()) + 0.7152 * channel(c.green()) + 0.0722 * channel(c.blue());
}

double contrast(const QColor &a, const QColor &b) {
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    return (qMax(la, lb) + 0.05) / (qMin(la, lb) + 0.05);
}

QTextCharFormat formatAt(QTextDocument *doc, int pos) {
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            if (pos >= f.position() && pos < f.position() + f.length()) return f.charFormat();
        }
    }
    return QTextCharFormat();
}

QColor foregroundOf(QTextDocument *doc, const QString &needle, int offset = 0) {
    const QString text = doc->toPlainText();
    const int idx = text.indexOf(needle);
    if (idx < 0) return QColor();
    const QTextCharFormat cf = formatAt(doc, idx + offset);
    return cf.foreground().color();
}

bool hasToken(const QVector<syntax::Token> &tokens, const QString &code, const QString &lexeme,
              syntax::TokenKind kind) {
    for (const auto &t : tokens) {
        if (t.kind == kind && code.mid(t.start, t.length) == lexeme) return true;
    }
    return false;
}

} // namespace

class SyntaxTest : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        Theme::instance().setMode(Theme::Mode::Dark);
    }

    void normalizeAndDetect() {
        QCOMPARE(syntax::normalizeLanguage(QStringLiteral("py")), QString("python"));
        QCOMPARE(syntax::normalizeLanguage(QStringLiteral("C++")), QString("cpp"));
        QCOMPARE(syntax::normalizeLanguage(QStringLiteral("bash")), QString("sh"));
        QCOMPARE(syntax::normalizeLanguage(QStringLiteral("yml")), QString("yaml"));
        QCOMPARE(syntax::normalizeLanguage(QStringLiteral("jsonc")), QString("json"));
        QVERIFY(syntax::normalizeLanguage(QStringLiteral("cobol")).isEmpty());
        QVERIFY(syntax::normalizeLanguage(QStringLiteral("text")).isEmpty());

        QCOMPARE(syntax::detectLanguage(QStringLiteral("python"), QString()), QString("python"));
        QVERIFY(syntax::detectLanguage(QStringLiteral("text"), QStringLiteral("def f(): pass")).isEmpty());
        QCOMPARE(syntax::detectLanguage(QString(), QStringLiteral("def greet(name):\n    return 1")),
                 QString("python"));
        QCOMPARE(syntax::detectLanguage(QString(), QStringLiteral("{\"a\": 1, \"b\": true}")),
                 QString("json"));
        QCOMPARE(syntax::detectLanguage(QString(),
                                        QStringLiteral("diff --git a/x b/x\n@@ -1 +1 @@\n-a\n+b")),
                 QString("diff"));
        QCOMPARE(syntax::detectLanguage(QString(), QStringLiteral("#!/bin/bash\necho hi")),
                 QString("sh"));
        QCOMPARE(syntax::detectLanguage(QString(),
                                        QStringLiteral("#include <stdio.h>\nint main() { return 0; }")),
                 QString("cpp"));
        QCOMPARE(syntax::detectLanguage(QString(), QStringLiteral("name: demo\ncount: 3")),
                 QString("yaml"));
        QVERIFY(syntax::detectLanguage(QString(), QStringLiteral("Just a plain prose sentence.")).isEmpty());
    }

    void tokenizerCoversCommonLanguages_data() {
        QTest::addColumn<QString>("language");
        QTest::addColumn<QString>("code");
        QTest::addColumn<QString>("lexeme");
        QTest::addColumn<int>("kind");

        const int kw = int(syntax::TokenKind::Keyword);
        const int str = int(syntax::TokenKind::String);
        const int num = int(syntax::TokenKind::Number);
        const int com = int(syntax::TokenKind::Comment);
        const int typ = int(syntax::TokenKind::Type);
        const int bi = int(syntax::TokenKind::Builtin);
        const int add = int(syntax::TokenKind::Added);
        const int rem = int(syntax::TokenKind::Removed);
        const int hunk = int(syntax::TokenKind::Hunk);
        const int punct = int(syntax::TokenKind::Punctuation);

        const QString shCode = QStringLiteral(
            "# build project\n"
            "echo \"hi\" $HOME\n"
            "if true; then\n"
            "  exit 0\n"
            "fi\n");
        QTest::newRow("sh-comment") << QString("sh") << shCode << QString("# build project") << com;
        QTest::newRow("sh-builtin") << QString("sh") << shCode << QString("echo") << bi;
        QTest::newRow("sh-string") << QString("sh") << shCode << QString("\"hi\"") << str;
        QTest::newRow("sh-var") << QString("sh") << shCode << QString("$HOME") << typ;
        QTest::newRow("sh-keyword") << QString("sh") << shCode << QString("if") << kw;
        QTest::newRow("sh-number") << QString("sh") << shCode << QString("0") << num;

        const QString pyCode = QStringLiteral(
            "def greet(name):\n"
            "    # note\n"
            "    return \"Hello \" + str(42)\n");
        QTest::newRow("py-keyword") << QString("python") << pyCode << QString("def") << kw;
        QTest::newRow("py-string") << QString("python") << pyCode << QString("\"Hello \"") << str;
        QTest::newRow("py-comment") << QString("python") << pyCode << QString("# note") << com;
        QTest::newRow("py-type") << QString("python") << pyCode << QString("str") << typ;
        QTest::newRow("py-number") << QString("python") << pyCode << QString("42") << num;

        const QString jsonCode = QStringLiteral("{\"name\": \"demo\", \"count\": 3, \"ok\": true}");
        QTest::newRow("json-string") << QString("json") << jsonCode << QString("\"name\"") << str;
        QTest::newRow("json-number") << QString("json") << jsonCode << QString("3") << num;
        QTest::newRow("json-keyword") << QString("json") << jsonCode << QString("true") << kw;
        QTest::newRow("json-punct") << QString("json") << jsonCode << QString("{") << punct;

        const QString cppCode = QStringLiteral(
            "#include <stdio.h>\n"
            "int main() {\n"
            "  // comment\n"
            "  const char *s = \"hi\";\n"
            "  return 1;\n"
            "}\n");
        QTest::newRow("cpp-preproc") << QString("cpp") << cppCode << QString("#include") << kw;
        QTest::newRow("cpp-type") << QString("cpp") << cppCode << QString("int") << typ;
        QTest::newRow("cpp-comment") << QString("cpp") << cppCode << QString("// comment") << com;
        QTest::newRow("cpp-string") << QString("cpp") << cppCode << QString("\"hi\"") << str;
        QTest::newRow("cpp-number") << QString("cpp") << cppCode << QString("1") << num;

        const QString rustCode = QStringLiteral(
            "fn main() {\n"
            "    let mut x: i32 = 42; // hi\n"
            "    println!(\"{}\", x);\n"
            "}\n");
        QTest::newRow("rust-keyword") << QString("rust") << rustCode << QString("fn") << kw;
        QTest::newRow("rust-type") << QString("rust") << rustCode << QString("i32") << typ;
        QTest::newRow("rust-number") << QString("rust") << rustCode << QString("42") << num;
        QTest::newRow("rust-comment") << QString("rust") << rustCode << QString("// hi") << com;
        QTest::newRow("rust-builtin") << QString("rust") << rustCode << QString("println") << bi;

        const QString goCode = QStringLiteral(
            "package main\n"
            "func main() {\n"
            "    fmt.Println(\"hi\") // ok\n"
            "}\n");
        QTest::newRow("go-keyword") << QString("go") << goCode << QString("package") << kw;
        QTest::newRow("go-builtin") << QString("go") << goCode << QString("fmt") << bi;
        QTest::newRow("go-string") << QString("go") << goCode << QString("\"hi\"") << str;
        QTest::newRow("go-comment") << QString("go") << goCode << QString("// ok") << com;

        const QString jsCode = QStringLiteral(
            "const x = 42; // note\n"
            "function greet(name) {\n"
            "  console.log(\"hi \" + name);\n"
            "}\n");
        QTest::newRow("js-keyword") << QString("js") << jsCode << QString("const") << kw;
        QTest::newRow("js-number") << QString("js") << jsCode << QString("42") << num;
        QTest::newRow("js-comment") << QString("js") << jsCode << QString("// note") << com;
        QTest::newRow("js-builtin") << QString("js") << jsCode << QString("console") << bi;

        const QString tsCode = QStringLiteral("interface User { name: string; }\nconst n: number = 1;");
        QTest::newRow("ts-keyword") << QString("ts") << tsCode << QString("interface") << kw;
        QTest::newRow("ts-type") << QString("ts") << tsCode << QString("string") << typ;
        QTest::newRow("ts-number") << QString("ts") << tsCode << QString("1") << num;

        const QString yamlCode = QStringLiteral("# config\nname: demo\ncount: 3\nenabled: true\n");
        QTest::newRow("yaml-comment") << QString("yaml") << yamlCode << QString("# config") << com;
        QTest::newRow("yaml-number") << QString("yaml") << yamlCode << QString("3") << num;
        QTest::newRow("yaml-keyword") << QString("yaml") << yamlCode << QString("true") << kw;

        const QString htmlCode = QStringLiteral("<div class=\"box\"><!-- c -->text</div>");
        QTest::newRow("html-tag") << QString("html") << htmlCode << QString("div") << typ;
        QTest::newRow("html-attr") << QString("html") << htmlCode << QString("class") << bi;
        QTest::newRow("html-string") << QString("html") << htmlCode << QString("\"box\"") << str;
        QTest::newRow("html-comment") << QString("html") << htmlCode << QString("<!-- c -->") << com;

        const QString cssCode = QStringLiteral("/* style */\n.box { color: #ff00aa; margin: 10px; }");
        QTest::newRow("css-comment") << QString("css") << cssCode << QString("/* style */") << com;
        QTest::newRow("css-hex") << QString("css") << cssCode << QString("#ff00aa") << num;
        QTest::newRow("css-number") << QString("css") << cssCode << QString("10px") << num;

        const QString diffCode = QStringLiteral(
            "diff --git a/x b/x\n"
            "@@ -1 +1 @@\n"
            "-old line\n"
            "+new line\n"
            " context\n");
        QTest::newRow("diff-header") << QString("diff") << diffCode << QString("diff --git a/x b/x") << hunk;
        QTest::newRow("diff-hunk") << QString("diff") << diffCode << QString("@@ -1 +1 @@") << hunk;
        QTest::newRow("diff-removed") << QString("diff") << diffCode << QString("-old line") << rem;
        QTest::newRow("diff-added") << QString("diff") << diffCode << QString("+new line") << add;
    }

    void tokenizerCoversCommonLanguages() {
        QFETCH(QString, language);
        QFETCH(QString, code);
        QFETCH(QString, lexeme);
        QFETCH(int, kind);
        const QVector<syntax::Token> tokens = syntax::tokenize(language, code);
        QVERIFY2(hasToken(tokens, code, lexeme, syntax::TokenKind(kind)),
                 qPrintable(QStringLiteral("%1 tokenizer did not mark '%2' as kind %3")
                                .arg(language, lexeme).arg(kind)));
        // Spans are in-bounds and non-overlapping (sorted by start).
        int lastEnd = 0;
        for (const auto &t : tokens) {
            QVERIFY(t.start >= 0);
            QVERIFY(t.length > 0);
            QVERIFY(t.start + t.length <= code.size());
            QVERIFY(t.start >= lastEnd);
            lastEnd = t.start + t.length;
        }
    }

    void tokenizerFallbackAndSpanIntegrity() {
        const QString prose = QStringLiteral("Just a sentence with no known grammar.");
        QVERIFY(syntax::tokenize(QString(), prose).isEmpty());
        QVERIFY(syntax::tokenize(QStringLiteral("cobol"), prose).isEmpty());

        const QString py = QStringLiteral("print(\"hi\")\n\n# tail\nx = 1\n");
        const auto toks = syntax::tokenize(QStringLiteral("python"), py);
        QVERIFY(!toks.isEmpty());
        for (const auto &t : toks) {
            QVERIFY(t.start >= 0 && t.length > 0);
            QVERIFY(t.start + t.length <= py.size());
        }
        // No token may cover a newline character (line-based lexers exclude it).
        for (const auto &t : toks)
            QVERIFY(!py.mid(t.start, t.length).contains(QLatin1Char('\n')));
    }

    void themeTokensReadableInBothModes() {
        for (bool dark : {true, false}) {
            const Theme::Tokens tk = Theme::tokensFor(dark);
            const QList<QColor> colors = {
                tk.syntaxKeyword, tk.syntaxString, tk.syntaxNumber, tk.syntaxComment,
                tk.syntaxType, tk.syntaxBuiltin, tk.syntaxFunction, tk.syntaxPunctuation,
                tk.syntaxAdded, tk.syntaxRemoved, tk.syntaxHunk,
            };
            for (const QColor &c : colors) {
                QVERIFY(c.isValid());
                QCOMPARE(c.alpha(), 255);
                QVERIFY2(contrast(c, tk.code) >= 4.5,
                         qPrintable(QStringLiteral("%1 contrast %2 on code bg")
                                        .arg(c.name()).arg(contrast(c, tk.code))));
            }
            QCOMPARE(syntax::colorFor(syntax::TokenKind::Keyword, tk), tk.syntaxKeyword);
            QCOMPARE(syntax::colorFor(syntax::TokenKind::Added, tk), tk.syntaxAdded);
            QVERIFY(tk.syntaxKeyword != tk.syntaxString);
            QVERIFY(tk.syntaxString != tk.syntaxNumber);
            QVERIFY(tk.syntaxAdded != tk.syntaxRemoved);
        }
        QVERIFY(Theme::tokensFor(true).syntaxKeyword != Theme::tokensFor(false).syntaxKeyword);
    }

    void agentCodeBlocksAreColoredAndCopyable() {
        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        const QString md = QStringLiteral(
            "Here is some code:\n\n"
            "```python\n"
            "def greet(name):\n"
            "    # note\n"
            "    return \"Hello \" + str(42)\n"
            "```\n\n"
            "```json\n"
            "{\"ok\": true, \"n\": 3}\n"
            "```\n\n"
            "```diff\n"
            "@@ -1 +1 @@\n"
            "-old\n"
            "+new\n"
            "```\n\n"
            "```cobolx\n"
            "PROGRAM-ID.\n"
            "```\n");
        chat.appendAgentReply(md);
        QTRY_VERIFY(!chat.blocks().isEmpty());
        ChatBlock *agent = chat.blocks().last();
        QCOMPARE(agent->kind(), ChatBlock::Agent);
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QTextDocument *doc = body->document();
        const QString plain = doc->toPlainText();
        // Exact code text (indentation, quotes, diff markers) is preserved.
        QVERIFY(plain.contains(QStringLiteral("def greet(name):")));
        QVERIFY(plain.contains(QStringLiteral("    # note")));
        QVERIFY(plain.contains(QStringLiteral("    return \"Hello \" + str(42)")));
        QVERIFY(plain.contains(QStringLiteral("@@ -1 +1 @@")));
        QVERIFY(plain.contains(QStringLiteral("-old\n+new")));

        const Theme::Tokens tk = Theme::instance().tokens();
        QCOMPARE(foregroundOf(doc, QStringLiteral("def "), 0), tk.syntaxKeyword);
        QCOMPARE(foregroundOf(doc, QStringLiteral("greet("), 1), tk.syntaxFunction);
        QCOMPARE(foregroundOf(doc, QStringLiteral("# note")), tk.syntaxComment);
        QCOMPARE(foregroundOf(doc, QStringLiteral("\"Hello \""), 1), tk.syntaxString);
        QCOMPARE(foregroundOf(doc, QStringLiteral("42")), tk.syntaxNumber);
        QCOMPARE(foregroundOf(doc, QStringLiteral("str("), 0), tk.syntaxType);
        QCOMPARE(foregroundOf(doc, QStringLiteral("\"ok\""), 1), tk.syntaxString);
        QCOMPARE(foregroundOf(doc, QStringLiteral("true")), tk.syntaxKeyword);
        QCOMPARE(foregroundOf(doc, QStringLiteral("3}"), 0), tk.syntaxNumber);
        QCOMPARE(foregroundOf(doc, QStringLiteral("@@ -1 +1 @@")), tk.syntaxHunk);
        QCOMPARE(foregroundOf(doc, QStringLiteral("-old")), tk.syntaxRemoved);
        QCOMPARE(foregroundOf(doc, QStringLiteral("+new")), tk.syntaxAdded);

        // Unknown fence language stays plain: no syntax token colour applied.
        const QColor unknownFg = foregroundOf(doc, QStringLiteral("PROGRAM-ID"));
        QVERIFY(unknownFg != tk.syntaxKeyword);
        QVERIFY(unknownFg != tk.syntaxString);
        QVERIFY(unknownFg != tk.syntaxNumber);
        QVERIFY(unknownFg != tk.syntaxType);
        QVERIFY(unknownFg != tk.syntaxComment);

        // Code block keeps the theme code background.
        const int defIdx = plain.indexOf(QStringLiteral("def greet"));
        QTextBlock codeBlock = doc->findBlock(defIdx);
        QVERIFY(codeBlock.isValid());
        QCOMPARE(codeBlock.blockFormat().background().color(), tk.code);

        // Selection keeps exact code text; quote and copy use it verbatim.
        const int codeStart = plain.indexOf(QStringLiteral("def greet"));
        int codeEnd = plain.indexOf(QStringLiteral("{\"ok\""), codeStart);
        if (codeEnd <= codeStart) codeEnd = codeStart + 60;
        while (codeEnd > codeStart && plain.at(codeEnd - 1).isSpace()) --codeEnd;
        QTest::qWait(80); // let layout/scroll settling finish before selecting
        QTextCursor clearSel(doc);
        clearSel.setPosition(0);
        body->setTextCursor(clearSel);
        QTextCursor c(doc);
        c.setPosition(codeStart);
        c.setPosition(codeEnd, QTextCursor::KeepAnchor);
        body->setTextCursor(c);
        QTRY_VERIFY(chat.isSelectionBubbleVisible());
        QVERIFY(chat.selectedText().contains(QStringLiteral("def greet(name):")));
        QVERIFY(chat.selectedText().contains(QStringLiteral("    # note")));
        auto *quoteBtn = chat.selectionBubble()
            ? chat.selectionBubble()->findChild<QPushButton *>(QStringLiteral("selectionBubbleQuote"))
            : nullptr;
        QVERIFY(quoteBtn);
        const QString selected = chat.selectedText();
        quoteBtn->click();
        QTRY_VERIFY(chat.hasQuote());
        QCOMPARE(chat.quoteText(), selected.trimmed());

        // Copy on the selection copies the exact selected code.
        QTextCursor clearSel2(doc);
        clearSel2.setPosition(0);
        body->setTextCursor(clearSel2);
        QTextCursor c2(doc);
        c2.setPosition(codeStart);
        c2.setPosition(codeEnd, QTextCursor::KeepAnchor);
        body->setTextCursor(c2);
        QTRY_VERIFY(chat.isSelectionBubbleVisible());
        auto *copyBtn = chat.selectionBubble()
            ? chat.selectionBubble()->findChild<QPushButton *>(QStringLiteral("selectionBubbleCopy"))
            : nullptr;
        QVERIFY(copyBtn);
        copyBtn->click();
        QCOMPARE(QApplication::clipboard()->text(), selected);

        chat.hide();
    }

    void toolOutputsHighlightedWithoutBreakingStatus() {
        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        const QString json = QStringLiteral(
            "{\n"
            "  \"name\": \"demo\",\n"
            "  \"count\": 3,\n"
            "  \"ok\": true\n"
            "}\n");
        chat.addToolCall(QStringLiteral("t1"), QStringLiteral("read config.json"), QStringLiteral("read"));
        chat.updateToolCall(QStringLiteral("t1"), QStringLiteral("completed"), json);
        QTRY_COMPARE(chat.blockCount(), 1);
        ChatBlock *tool = chat.blocks().last();
        QCOMPARE(tool->kind(), ChatBlock::Tool);
        QCOMPARE(tool->toolStatus(), QStringLiteral("completed"));
        QCOMPARE(tool->toolOutput(), json);
        auto *badge = tool->findChild<QLabel *>(QStringLiteral("statusBadge"));
        QVERIFY(badge);
        QCOMPARE(badge->text(), QStringLiteral("Done"));
        auto *body = tool->findChild<QTextEdit *>(QStringLiteral("toolBody"));
        QVERIFY(body);
        const Theme::Tokens tk = Theme::instance().tokens();
        QCOMPARE(foregroundOf(body->document(), QStringLiteral("\"name\""), 1), tk.syntaxString);
        QCOMPARE(foregroundOf(body->document(), QStringLiteral("3,"), 0), tk.syntaxNumber);
        QCOMPARE(foregroundOf(body->document(), QStringLiteral("true")), tk.syntaxKeyword);

        const QString diff = QStringLiteral(
            "diff --git a/x b/x\n"
            "@@ -1 +1 @@\n"
            "-old\n"
            "+new\n");
        chat.addToolCall(QStringLiteral("t2"), QStringLiteral("run patch"), QStringLiteral("execute"));
        chat.updateToolCall(QStringLiteral("t2"), QStringLiteral("failed"), diff);
        QTRY_COMPARE(chat.blockCount(), 2);
        ChatBlock *tool2 = chat.blocks().last();
        QCOMPARE(tool2->toolStatus(), QStringLiteral("failed"));
        QCOMPARE(tool2->toolOutput(), diff);
        auto *badge2 = tool2->findChild<QLabel *>(QStringLiteral("statusBadge"));
        QVERIFY(badge2);
        QCOMPARE(badge2->text(), QStringLiteral("Failed"));
        QVERIFY(tool2->isExpanded()); // failures open automatically
        auto *body2 = tool2->findChild<QTextEdit *>(QStringLiteral("toolBody"));
        QVERIFY(body2);
        QCOMPARE(foregroundOf(body2->document(), QStringLiteral("-old")), tk.syntaxRemoved);
        QCOMPARE(foregroundOf(body2->document(), QStringLiteral("+new")), tk.syntaxAdded);
        QCOMPARE(foregroundOf(body2->document(), QStringLiteral("@@ -1 +1 @@")), tk.syntaxHunk);

        // Plain prose tool output stays uncolored and intact.
        const QString prose = QStringLiteral("line one\nline two\n");
        chat.addToolCall(QStringLiteral("t3"), QStringLiteral("run report"), QStringLiteral("execute"));
        chat.updateToolCall(QStringLiteral("t3"), QStringLiteral("completed"), prose);
        QTRY_COMPARE(chat.blockCount(), 3);
        ChatBlock *tool3 = chat.blocks().last();
        QCOMPARE(tool3->toolOutput(), prose);
        chat.hide();
    }

    void themeSwitchRecolorsCode() {
        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        chat.appendAgentReply(QStringLiteral("```python\ndef f():\n    return 1\n```\n"));
        ChatBlock *agent = chat.blocks().last();
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        Theme::instance().setMode(Theme::Mode::Dark);
        QTRY_COMPARE(foregroundOf(body->document(), QStringLiteral("def")),
                     Theme::tokensFor(true).syntaxKeyword);
        Theme::instance().setMode(Theme::Mode::Light);
        QTRY_COMPARE(foregroundOf(body->document(), QStringLiteral("def")),
                     Theme::tokensFor(false).syntaxKeyword);
        QCOMPARE(foregroundOf(body->document(), QStringLiteral("1")),
                 Theme::tokensFor(false).syntaxNumber);
        Theme::instance().setMode(Theme::Mode::Dark);
        chat.hide();
    }

    void markdownStructureStillRendered() {
        ChatPane chat;
        chat.resize(900, 700);
        chat.show();
        const QString md = QStringLiteral(
            "## Heading\n\n"
            "| A | B |\n|---|---|\n| 1 | 2 |\n\n"
            "Inline `code` and **bold** text.\n\n"
            "```sh\n"
            "echo \"hi\"\n"
            "```\n");
        chat.appendAgentReply(md);
        ChatBlock *agent = chat.blocks().last();
        auto *body = agent->findChild<QTextEdit *>(QStringLiteral("agentBody"));
        QVERIFY(body);
        QTextDocument *doc = body->document();
        bool foundTable = false;
        for (QTextFrame *f : doc->rootFrame()->childFrames())
            if (qobject_cast<QTextTable *>(f)) foundTable = true;
        QVERIFY(foundTable);
        QVERIFY(doc->toPlainText().contains(QStringLiteral("Heading")));
        QVERIFY(doc->toPlainText().contains(QStringLiteral("echo \"hi\"")));
        const Theme::Tokens tk = Theme::instance().tokens();
        QCOMPARE(foregroundOf(doc, QStringLiteral("echo"), 0), tk.syntaxBuiltin);
        QCOMPARE(foregroundOf(doc, QStringLiteral("\"hi\""), 0), tk.syntaxString);
        chat.hide();
    }
};

int main(int argc, char **argv) {
    QTemporaryDir config;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("AnivizaTest"));
    app.setApplicationName(QStringLiteral("ConsiglioSyntaxTest"));
    SyntaxTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_syntax.moc"
