#include "syntax.h"

#include <QHash>
#include <QSet>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>

namespace syntax {
namespace {

QSet<QString> wordSet(std::initializer_list<const char *> words) {
    QSet<QString> out;
    for (const char *w : words) out.insert(QString::fromLatin1(w));
    return out;
}

struct LexerConfig {
    QSet<QString> keywords;
    QSet<QString> types;
    QSet<QString> builtins;
    QStringList lineComments;
    QString blockStart, blockEnd;
    bool preprocessor = false;
    bool tripleQuotes = false;
    bool backtick = false;
    bool multilineQuote = false;
    bool classifyCall = false;
    bool dollarVars = false;
    bool lifetimes = false;
    bool hexColors = false;
};

void addToken(QVector<Token> &out, int start, int length, TokenKind kind) {
    if (length > 0 && kind != TokenKind::Plain) out.append({start, length, kind});
}

bool atLineStart(const QString &code, int i) {
    while (i > 0) {
        const QChar c = code.at(i - 1);
        if (c == QLatin1Char('\n')) return true;
        if (!c.isSpace()) return false;
        --i;
    }
    return true;
}

void tokenizeGeneric(const QString &code, const LexerConfig &cfg, QVector<Token> &out) {
    const int n = code.size();
    int i = 0;
    while (i < n) {
        const QChar c = code.at(i);
        if (c == QLatin1Char('\n')) { ++i; continue; }
        if (c.isSpace()) { ++i; continue; }

        bool handled = false;
        for (const QString &marker : cfg.lineComments) {
            if (!marker.isEmpty() && code.midRef(i, marker.size()) == marker) {
                const int s = i;
                while (i < n && code.at(i) != QLatin1Char('\n')) ++i;
                addToken(out, s, i - s, TokenKind::Comment);
                handled = true;
                break;
            }
        }
        if (handled) continue;

        if (cfg.preprocessor && c == QLatin1Char('#') && atLineStart(code, i)) {
            const int s = i;
            ++i;
            while (i < n && (code.at(i).isLetterOrNumber() || code.at(i) == QLatin1Char('_'))) ++i;
            addToken(out, s, i - s, TokenKind::Keyword);
            continue;
        }

        if (!cfg.blockStart.isEmpty() && code.midRef(i, cfg.blockStart.size()) == cfg.blockStart) {
            const int s = i;
            const int end = code.indexOf(cfg.blockEnd, i + cfg.blockStart.size());
            i = end < 0 ? n : end + cfg.blockEnd.size();
            addToken(out, s, i - s, TokenKind::Comment);
            continue;
        }

        if (cfg.tripleQuotes) {
            const QStringRef three = code.midRef(i, 3);
            if (three == QLatin1String("\"\"\"") || three == QLatin1String("'''")) {
                const QString q = three.toString();
                const int s = i;
                const int end = code.indexOf(q, i + 3);
                i = end < 0 ? n : end + 3;
                addToken(out, s, i - s, TokenKind::String);
                continue;
            }
        }

        if (c == QLatin1Char('"') || c == QLatin1Char('\'')
            || (cfg.backtick && c == QLatin1Char('`'))) {
            // Rust-style lifetime ('a) is not a character literal.
            if (c == QLatin1Char('\'') && cfg.lifetimes && i + 2 < n
                && code.at(i + 1).isLetter() && code.at(i + 2) != QLatin1Char('\'')) {
                const int s = i;
                ++i;
                while (i < n && (code.at(i).isLetterOrNumber() || code.at(i) == QLatin1Char('_'))) ++i;
                addToken(out, s, i - s, TokenKind::Type);
                continue;
            }
            const int s = i;
            const QChar quote = c;
            ++i;
            while (i < n) {
                if (code.at(i) == QLatin1Char('\\') && i + 1 < n) { i += 2; continue; }
                if (code.at(i) == quote) { ++i; break; }
                if (code.at(i) == QLatin1Char('\n') && quote != QLatin1Char('`') && !cfg.multilineQuote) break;
                ++i;
            }
            addToken(out, s, i - s, TokenKind::String);
            continue;
        }

        if (cfg.hexColors && c == QLatin1Char('#')) {
            int j = i + 1;
            while (j < n && code.at(j).isLetterOrNumber()) ++j;
            const int len = j - (i + 1);
            if (len == 3 || len == 4 || len == 6 || len == 8) {
                const QString hex = code.mid(i + 1, len);
                bool ok = true;
                for (const QChar h : hex) {
                    if (!((h >= QLatin1Char('0') && h <= QLatin1Char('9'))
                          || (h >= QLatin1Char('a') && h <= QLatin1Char('f'))
                          || (h >= QLatin1Char('A') && h <= QLatin1Char('F')))) { ok = false; break; }
                }
                if (ok) {
                    addToken(out, i, j - i, TokenKind::Number);
                    i = j;
                    continue;
                }
            }
        }

        if (cfg.dollarVars && c == QLatin1Char('$')) {
            const int s = i;
            ++i;
            if (i < n && code.at(i) == QLatin1Char('{')) {
                const int end = code.indexOf(QLatin1Char('}'), i + 1);
                i = end < 0 ? n : end + 1;
                addToken(out, s, i - s, TokenKind::Type);
                continue;
            }
            while (i < n && (code.at(i).isLetterOrNumber() || code.at(i) == QLatin1Char('_')
                              || code.at(i) == QLatin1Char('*') || code.at(i) == QLatin1Char('@')
                              || code.at(i) == QLatin1Char('#') || code.at(i) == QLatin1Char('?'))) ++i;
            if (i > s + 1) addToken(out, s, i - s, TokenKind::Type);
            else addToken(out, s, 1, TokenKind::Punctuation);
            continue;
        }

        if (c.isDigit() || (c == QLatin1Char('.') && i + 1 < n && code.at(i + 1).isDigit())) {
            const int s = i;
            ++i;
            while (i < n) {
                const QChar d = code.at(i);
                if (d.isLetterOrNumber() || d == QLatin1Char('_') || d == QLatin1Char('.')) { ++i; continue; }
                if ((d == QLatin1Char('+') || d == QLatin1Char('-'))
                    && i > s && (code.at(i - 1) == QLatin1Char('e') || code.at(i - 1) == QLatin1Char('E'))) { ++i; continue; }
                break;
            }
            addToken(out, s, i - s, TokenKind::Number);
            continue;
        }

        if (c.isLetter() || c == QLatin1Char('_')) {
            const int s = i;
            ++i;
            while (i < n && (code.at(i).isLetterOrNumber() || code.at(i) == QLatin1Char('_'))) ++i;
            const QString word = code.mid(s, i - s);
            TokenKind kind = TokenKind::Plain;
            if (cfg.keywords.contains(word)) kind = TokenKind::Keyword;
            else if (cfg.types.contains(word)) kind = TokenKind::Type;
            else if (cfg.builtins.contains(word)) kind = TokenKind::Builtin;
            else if (cfg.classifyCall) {
                int j = i;
                while (j < n && code.at(j).isSpace() && code.at(j) != QLatin1Char('\n')) ++j;
                if (j < n && code.at(j) == QLatin1Char('(')) kind = TokenKind::Function;
            }
            addToken(out, s, i - s, kind);
            continue;
        }

        if (QStringLiteral("(){}[];,.?:+-*/%=<>!&|^~@#\\").contains(c)) {
            addToken(out, i, 1, TokenKind::Punctuation);
            ++i;
            continue;
        }
        ++i;
    }
}

void tokenizeDiff(const QString &code, QVector<Token> &out) {
    const int n = code.size();
    int lineStart = 0;
    while (lineStart <= n) {
        int lineEnd = code.indexOf(QLatin1Char('\n'), lineStart);
        const bool last = lineEnd < 0;
        if (last) lineEnd = n;
        const int len = lineEnd - lineStart;
        if (len > 0) {
            const QString line = code.mid(lineStart, len);
            TokenKind kind = TokenKind::Plain;
            if (line.startsWith(QLatin1String("@@"))) kind = TokenKind::Hunk;
            else if (line.startsWith(QLatin1String("+++")) || line.startsWith(QLatin1String("---"))
                     || line.startsWith(QLatin1String("diff ")) || line.startsWith(QLatin1String("index "))) {
                kind = TokenKind::Hunk;
            } else if (line.startsWith(QLatin1Char('+'))) kind = TokenKind::Added;
            else if (line.startsWith(QLatin1Char('-'))) kind = TokenKind::Removed;
            addToken(out, lineStart, len, kind);
        }
        if (last) break;
        lineStart = lineEnd + 1;
    }
}

void tokenizeHtml(const QString &code, QVector<Token> &out) {
    const int n = code.size();
    int i = 0;
    while (i < n) {
        if (code.midRef(i, 4) == QLatin1String("<!--")) {
            const int s = i;
            const int end = code.indexOf(QLatin1String("-->"), i + 4);
            i = end < 0 ? n : end + 3;
            addToken(out, s, i - s, TokenKind::Comment);
            continue;
        }
        if (code.at(i) == QLatin1Char('<')) {
            const int s = i;
            ++i;
            if (i < n && (code.at(i) == QLatin1Char('/') || code.at(i) == QLatin1Char('!'))) ++i;
            addToken(out, s, i - s, TokenKind::Punctuation);
            // Tag name
            const int nameStart = i;
            while (i < n && (code.at(i).isLetterOrNumber() || code.at(i) == QLatin1Char('-')
                             || code.at(i) == QLatin1Char(':'))) ++i;
            if (i > nameStart) addToken(out, nameStart, i - nameStart, TokenKind::Type);
            // Attributes until '>'
            while (i < n && code.at(i) != QLatin1Char('>')) {
                const QChar c = code.at(i);
                if (c.isSpace()) { ++i; continue; }
                if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                    const int ss = i;
                    const QChar q = c;
                    ++i;
                    while (i < n && code.at(i) != q) {
                        if (code.at(i) == QLatin1Char('\\') && i + 1 < n) i += 2;
                        else ++i;
                    }
                    if (i < n) ++i;
                    addToken(out, ss, i - ss, TokenKind::String);
                    continue;
                }
                if (c.isLetter() || c == QLatin1Char('_') || c == QLatin1Char(':')) {
                    const int as = i;
                    while (i < n && (code.at(i).isLetterOrNumber() || code.at(i) == QLatin1Char('-')
                                     || code.at(i) == QLatin1Char('_') || code.at(i) == QLatin1Char(':'))) ++i;
                    addToken(out, as, i - as, TokenKind::Builtin);
                    continue;
                }
                addToken(out, i, 1, TokenKind::Punctuation);
                ++i;
            }
            if (i < n && code.at(i) == QLatin1Char('>')) {
                addToken(out, i, 1, TokenKind::Punctuation);
                ++i;
            }
            continue;
        }
        ++i;
    }
}

LexerConfig shConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("#")};
    c.backtick = true;
    c.dollarVars = true;
    c.keywords = wordSet({"if", "then", "else", "elif", "fi", "for", "while", "do", "done",
                          "case", "esac", "in", "function", "until", "select", "time", "return",
                          "local", "export", "readonly", "declare", "typeset", "alias", "unset",
                          "break", "continue", "exit", "source", "true", "false"});
    c.builtins = wordSet({"echo", "cd", "ls", "pwd", "grep", "egrep", "sed", "awk", "cat", "mkdir",
                          "rm", "cp", "mv", "chmod", "chown", "touch", "find", "sort", "head", "tail",
                          "cut", "tr", "uniq", "wc", "curl", "wget", "git", "python", "python3", "node",
                          "npm", "make", "cmake", "apt", "apt-get", "sudo", "systemctl", "printf",
                          "read", "test", "xargs", "tee", "tar", "ssh", "scp", "kill", "ps", "df",
                          "du", "which", "env", "set", "qemu-system-x86_64", "docker", "podman"});
    return c;
}

LexerConfig pythonConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("#")};
    c.tripleQuotes = true;
    c.classifyCall = true;
    c.keywords = wordSet({"and", "as", "assert", "async", "await", "break", "class", "continue",
                          "def", "del", "elif", "else", "except", "finally", "for", "from", "global",
                          "if", "import", "in", "is", "lambda", "nonlocal", "not", "or", "pass",
                          "raise", "return", "try", "while", "with", "yield", "match", "case"});
    c.types = wordSet({"int", "float", "str", "bytes", "bool", "list", "dict", "set", "tuple",
                       "frozenset", "complex", "object", "type", "None", "True", "False"});
    c.builtins = wordSet({"print", "len", "range", "enumerate", "zip", "map", "filter", "sorted",
                          "reversed", "sum", "min", "max", "abs", "open", "super", "isinstance",
                          "issubclass", "getattr", "setattr", "hasattr", "iter", "next", "any",
                          "all", "round", "repr", "hash", "id", "input", "format", "Exception",
                          "ValueError", "TypeError", "KeyError", "RuntimeError", "self"});
    return c;
}

LexerConfig jsonConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("//")};
    c.blockStart = QStringLiteral("/*");
    c.blockEnd = QStringLiteral("*/");
    c.keywords = wordSet({"true", "false", "null"});
    return c;
}

LexerConfig cppConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("//")};
    c.blockStart = QStringLiteral("/*");
    c.blockEnd = QStringLiteral("*/");
    c.preprocessor = true;
    c.classifyCall = true;
    c.keywords = wordSet({"if", "else", "for", "while", "do", "switch", "case", "default", "break",
                          "continue", "return", "goto", "try", "catch", "throw", "new", "delete",
                          "class", "struct", "enum", "union", "namespace", "using", "template",
                          "typename", "public", "private", "protected", "virtual", "override",
                          "final", "static", "const", "constexpr", "mutable", "extern", "inline",
                          "explicit", "friend", "operator", "this", "true", "false", "nullptr",
                          "sizeof", "auto", "register", "volatile", "typedef", "noexcept", "co_await"});
    c.types = wordSet({"void", "bool", "char", "short", "int", "long", "float", "double",
                       "unsigned", "signed", "wchar_t", "char8_t", "char16_t", "char32_t",
                       "size_t", "ssize_t", "ptrdiff_t", "int8_t", "int16_t", "int32_t", "int64_t",
                       "uint8_t", "uint16_t", "uint32_t", "uint64_t", "intptr_t", "uintptr_t",
                       "std", "string", "vector", "map", "set", "unique_ptr", "shared_ptr", "QString",
                       "QVector", "QWidget"});
    c.builtins = wordSet({"printf", "fprintf", "sprintf", "snprintf", "malloc", "free", "memcpy",
                          "memset", "strlen", "strcmp", "strcpy", "exit", "abort", "assert",
                          "main", "stdout", "stderr", "stdin"});
    return c;
}

LexerConfig rustConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("//")};
    c.blockStart = QStringLiteral("/*");
    c.blockEnd = QStringLiteral("*/");
    c.lifetimes = true;
    c.classifyCall = true;
    c.keywords = wordSet({"as", "async", "await", "break", "const", "continue", "crate", "dyn",
                          "else", "enum", "extern", "false", "fn", "for", "if", "impl", "in", "let",
                          "loop", "match", "mod", "move", "mut", "pub", "ref", "return", "self",
                          "Self", "static", "struct", "super", "trait", "true", "type", "unsafe",
                          "use", "where", "while", "yield"});
    c.types = wordSet({"bool", "char", "str", "i8", "i16", "i32", "i64", "i128", "isize", "u8",
                       "u16", "u32", "u64", "u128", "usize", "f32", "f64", "String", "Vec", "Option",
                       "Result", "Box", "Rc", "Arc", "HashMap", "HashSet", "Some", "None", "Ok",
                       "Err"});
    c.builtins = wordSet({"println", "print", "eprintln", "format", "vec", "panic", "assert",
                          "assert_eq", "dbg", "write", "writeln"});
    return c;
}

LexerConfig goConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("//")};
    c.blockStart = QStringLiteral("/*");
    c.blockEnd = QStringLiteral("*/");
    c.backtick = true;
    c.multilineQuote = true;
    c.classifyCall = true;
    c.keywords = wordSet({"break", "case", "chan", "const", "continue", "default", "defer", "else",
                          "fallthrough", "for", "func", "go", "goto", "if", "import", "interface",
                          "map", "package", "range", "return", "select", "struct", "switch", "type",
                          "var", "true", "false", "nil"});
    c.types = wordSet({"bool", "byte", "complex64", "complex128", "error", "float32", "float64",
                       "int", "int8", "int16", "int32", "int64", "rune", "string", "uint", "uint8",
                       "uint16", "uint32", "uint64", "uintptr", "any"});
    c.builtins = wordSet({"append", "cap", "close", "complex", "copy", "delete", "imag", "len",
                          "make", "new", "panic", "print", "println", "real", "recover", "fmt",
                          "os", "io", "strings", "errors"});
    return c;
}

LexerConfig jsConfig(bool typescript) {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("//")};
    c.blockStart = QStringLiteral("/*");
    c.blockEnd = QStringLiteral("*/");
    c.backtick = true;
    c.multilineQuote = true;
    c.classifyCall = true;
    c.keywords = wordSet({"async", "await", "break", "case", "catch", "class", "const", "continue",
                          "debugger", "default", "delete", "do", "else", "export", "extends",
                          "finally", "for", "function", "if", "import", "in", "instanceof", "let",
                          "new", "of", "return", "static", "super", "switch", "this", "throw", "try",
                          "typeof", "var", "void", "while", "with", "yield", "true", "false", "null",
                          "undefined", "from", "as"});
    c.types = wordSet({"Array", "Object", "String", "Number", "Boolean", "Date", "RegExp", "Map",
                       "Set", "Promise", "Error", "Symbol", "BigInt", "Function"});
    if (typescript) {
        c.keywords.unite(wordSet({"type", "interface", "implements", "enum", "namespace",
                                  "declare", "abstract", "readonly", "public", "private", "protected",
                                  "keyof", "infer", "satisfies", "asserts", "override"}));
        c.types.unite(wordSet({"any", "unknown", "never", "number", "string", "boolean", "object",
                               "symbol", "bigint", "unknown"}));
    }
    c.builtins = wordSet({"console", "document", "window", "globalThis", "Math", "JSON", "require",
                          "module", "exports", "process", "setTimeout", "setInterval", "clearTimeout",
                          "clearInterval", "parseInt", "parseFloat", "isNaN", "encodeURIComponent",
                          "decodeURIComponent", "fetch", "Promise", "Object", "Array"});
    return c;
}

LexerConfig yamlConfig() {
    LexerConfig c;
    c.lineComments = QStringList{QStringLiteral("#")};
    c.keywords = wordSet({"true", "false", "null", "yes", "no", "on", "off", "True", "False",
                          "Null", "~"});
    return c;
}

LexerConfig cssConfig() {
    LexerConfig c;
    c.blockStart = QStringLiteral("/*");
    c.blockEnd = QStringLiteral("*/");
    c.hexColors = true;
    c.builtins = wordSet({"important", "media", "import", "font-face", "keyframes", "supports",
                          "charset", "page", "layer", "container", "property", "root"});
    c.keywords = wordSet({"none", "auto", "inherit", "initial", "unset", "revert", "flex", "grid",
                          "block", "inline", "absolute", "relative", "fixed", "sticky", "hidden",
                          "visible"});
    return c;
}

} // namespace

QString normalizeLanguage(const QString &tag) {
    QString t = tag.trimmed().toLower();
    if (t.startsWith(QLatin1Char('.'))) t.remove(0, 1);
    if (t.isEmpty()) return QString();
    static const QHash<QString, QString> aliases = {
        {"sh", "sh"}, {"bash", "sh"}, {"zsh", "sh"}, {"shell", "sh"}, {"console", "sh"},
        {"fish", "sh"}, {"ksh", "sh"},
        {"python", "python"}, {"py", "python"}, {"python3", "python"}, {"py3", "python"},
        {"json", "json"}, {"jsonc", "json"}, {"json5", "json"},
        {"c", "cpp"}, {"cpp", "cpp"}, {"c++", "cpp"}, {"cc", "cpp"}, {"cxx", "cpp"},
        {"h", "cpp"}, {"hpp", "cpp"}, {"hh", "cpp"}, {"objc", "cpp"}, {"objcpp", "cpp"},
        {"rust", "rust"}, {"rs", "rust"}, {"go", "go"}, {"golang", "go"},
        {"js", "js"}, {"javascript", "js"}, {"mjs", "js"}, {"cjs", "js"}, {"jsx", "js"},
        {"node", "js"},
        {"ts", "ts"}, {"typescript", "ts"}, {"tsx", "ts"},
        {"yaml", "yaml"}, {"yml", "yaml"},
        {"html", "html"}, {"htm", "html"}, {"xml", "html"}, {"svg", "html"}, {"xhtml", "html"},
        {"css", "css"}, {"scss", "css"}, {"less", "css"},
        {"diff", "diff"}, {"patch", "diff"},
    };
    return aliases.value(t, QString());
}

QStringList languages() {
    return {QStringLiteral("sh"), QStringLiteral("python"), QStringLiteral("json"),
            QStringLiteral("cpp"), QStringLiteral("rust"), QStringLiteral("go"),
            QStringLiteral("js"), QStringLiteral("ts"), QStringLiteral("yaml"),
            QStringLiteral("html"), QStringLiteral("css"), QStringLiteral("diff")};
}

QString detectLanguage(const QString &tag, const QString &code) {
    const QString rawTag = tag.trimmed().toLower();
    if (rawTag == QLatin1String("text") || rawTag == QLatin1String("txt")
        || rawTag == QLatin1String("plain") || rawTag == QLatin1String("plaintext")
        || rawTag == QLatin1String("none") || rawTag == QLatin1String("output"))
        return QString();
    const QString known = normalizeLanguage(tag);
    if (!known.isEmpty()) return known;
    const QString t = code.trimmed();
    if (t.isEmpty()) return QString();

    if (t.startsWith(QLatin1String("diff --git")) || t.startsWith(QLatin1String("--- "))
        || t.startsWith(QLatin1String("@@ "))) {
        if (t.contains(QLatin1String("\n+")) || t.contains(QLatin1String("\n-"))
            || t.startsWith(QLatin1String("diff --git")) || t.startsWith(QLatin1String("@@")))
            return QStringLiteral("diff");
    }
    if ((t.startsWith(QLatin1Char('{')) || t.startsWith(QLatin1Char('[')))
        && t.contains(QLatin1Char('"')) && t.contains(QLatin1Char(':')))
        return QStringLiteral("json");
    if (t.startsWith(QLatin1String("#!/bin/sh")) || t.startsWith(QLatin1String("#!/bin/bash"))
        || t.startsWith(QLatin1String("#!/usr/bin/env bash"))
        || t.startsWith(QLatin1String("#!/usr/bin/env sh")))
        return QStringLiteral("sh");
    if (t.contains(QLatin1String("#include")) || t.contains(QLatin1String("std::"))
        || t.contains(QLatin1String("int main(")) || t.contains(QLatin1String("template<")))
        return QStringLiteral("cpp");
    if (t.startsWith(QLatin1String("package main")) || t.contains(QLatin1String("func main(")))
        return QStringLiteral("go");
    if (t.contains(QLatin1String("fn ")) && (t.contains(QLatin1String("let ")) || t.contains(QLatin1String("->"))))
        return QStringLiteral("rust");
    if ((t.contains(QLatin1String("def ")) || t.contains(QLatin1String("import ")))
        && t.contains(QLatin1Char(':')))
        return QStringLiteral("python");
    if (t.contains(QLatin1String("function ")) || t.contains(QLatin1String("=>"))
        || t.contains(QLatin1String("console.log")) || t.contains(QLatin1String("const "))
        || t.contains(QLatin1String("let ")))
        return QStringLiteral("js");
    if (t.startsWith(QLatin1String("<!DOCTYPE"), Qt::CaseInsensitive)
        || t.startsWith(QLatin1String("<html"), Qt::CaseInsensitive)
        || t.contains(QLatin1String("<div")) || t.contains(QLatin1String("</")))
        return QStringLiteral("html");
    if (t.contains(QLatin1String("/*")) && t.contains(QLatin1String("*/"))
        && t.contains(QLatin1Char('{')) && t.contains(QLatin1Char(':')) && t.contains(QLatin1Char(';')))
        return QStringLiteral("css");

    // YAML: two or more bare `key:` / `key: value` lines.
    const QStringList lines = t.split(QLatin1Char('\n'));
    int yamlLines = 0;
    int shellLines = 0;
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
        if (!line.startsWith(QLatin1Char('-'))) {
            const int colon = line.indexOf(QLatin1String(": "));
            if (colon > 0 && !line.left(colon).contains(QLatin1Char(' '))
                && !line.left(colon).contains(QLatin1Char('/')))
                ++yamlLines;
            else if (line.endsWith(QLatin1Char(':')) && !line.contains(QLatin1Char(' ')))
                ++yamlLines;
        }
        static const QStringList shellStarts = {"$ ", "sudo ", "apt ", "apt-get ", "git ", "cd ",
                                                "ls ", "echo ", "mkdir ", "rm ", "cp ", "mv ",
                                                "curl ", "wget ", "cmake ", "make ", "export ",
                                                "python3 ", "systemctl ", "chmod "};
        for (const QString &p : shellStarts)
            if (line.startsWith(p)) { ++shellLines; break; }
    }
    if (yamlLines >= 2 && yamlLines >= shellLines) return QStringLiteral("yaml");
    if (shellLines >= 2) return QStringLiteral("sh");
    return QString();
}

QVector<Token> tokenize(const QString &language, const QString &code) {
    const QString lang = normalizeLanguage(language);
    QVector<Token> out;
    if (lang.isEmpty() || code.isEmpty()) return out;
    LexerConfig cfg;
    bool custom = false;
    if (lang == QLatin1String("diff")) {
        tokenizeDiff(code, out);
        return out;
    } else if (lang == QLatin1String("html")) {
        tokenizeHtml(code, out);
        return out;
    } else if (lang == QLatin1String("sh")) cfg = shConfig();
    else if (lang == QLatin1String("python")) cfg = pythonConfig();
    else if (lang == QLatin1String("json")) cfg = jsonConfig();
    else if (lang == QLatin1String("cpp")) cfg = cppConfig();
    else if (lang == QLatin1String("rust")) cfg = rustConfig();
    else if (lang == QLatin1String("go")) cfg = goConfig();
    else if (lang == QLatin1String("js")) cfg = jsConfig(false);
    else if (lang == QLatin1String("ts")) cfg = jsConfig(true);
    else if (lang == QLatin1String("yaml")) cfg = yamlConfig();
    else if (lang == QLatin1String("css")) cfg = cssConfig();
    else custom = true;
    if (!custom) tokenizeGeneric(code, cfg, out);
    return out;
}

QColor colorFor(TokenKind kind, const Theme::Tokens &tokens) {
    switch (kind) {
        case TokenKind::Keyword: return tokens.syntaxKeyword;
        case TokenKind::String: return tokens.syntaxString;
        case TokenKind::Number: return tokens.syntaxNumber;
        case TokenKind::Comment: return tokens.syntaxComment;
        case TokenKind::Type: return tokens.syntaxType;
        case TokenKind::Builtin: return tokens.syntaxBuiltin;
        case TokenKind::Function: return tokens.syntaxFunction;
        case TokenKind::Added: return tokens.syntaxAdded;
        case TokenKind::Removed: return tokens.syntaxRemoved;
        case TokenKind::Hunk: return tokens.syntaxHunk;
        case TokenKind::Punctuation: return tokens.syntaxPunctuation;
        case TokenKind::Plain: break;
    }
    return tokens.text;
}

void highlightBlocks(const QVector<QTextBlock> &blocks, const QString &language,
                     const Theme::Tokens &tokens) {
    if (blocks.isEmpty()) return;
    const QString lang = normalizeLanguage(language);
    if (lang.isEmpty()) return;
    QString joined;
    QVector<int> blockStart;
    blockStart.reserve(blocks.size());
    for (int i = 0; i < blocks.size(); ++i) {
        if (i > 0) joined += QLatin1Char('\n');
        blockStart.append(joined.size());
        joined += blocks.at(i).text();
    }
    const QVector<Token> toks = tokenize(lang, joined);
    if (toks.isEmpty()) return;

    // Walk the tokens and each code block in order; tokens can span lines
    // (block comments, multi-line strings) and are split per block.
    QTextDocument *doc = const_cast<QTextDocument *>(blocks.first().document());
    if (!doc) return;
    QTextCursor cursor(doc);
    cursor.beginEditBlock();
    int bi = 0;
    for (const Token &tok : toks) {
        const int tokStart = tok.start;
        const int tokEnd = tok.start + tok.length;
        // Advance to the block that can contain tokStart.
        while (bi + 1 < blocks.size()) {
            const int nextStart = blockStart.at(bi + 1);
            if (tokStart >= nextStart) ++bi;
            else break;
        }
        int b = bi;
        while (b < blocks.size()) {
            const int bs = blockStart.at(b);
            const int blockTextLen = blocks.at(b).length(); // includes paragraph separator
            if (blockTextLen <= 0) { ++b; continue; }
            const int lineLen = blocks.at(b).text().length();
            if (bs > tokEnd) break;
            const int from = qMax(tokStart, bs) - bs;
            const int to = qMin(tokEnd, bs + lineLen) - bs;
            if (from < to && from >= 0 && to <= lineLen) {
                const int docFrom = blocks.at(b).position() + from;
                const int docTo = blocks.at(b).position() + to;
                cursor.setPosition(docFrom);
                cursor.setPosition(docTo, QTextCursor::KeepAnchor);
                QTextCharFormat fmt;
                fmt.setForeground(colorFor(tok.kind, tokens));
                if (tok.kind == TokenKind::Comment) fmt.setFontItalic(true);
                cursor.mergeCharFormat(fmt);
            }
            if (tokEnd <= bs + lineLen) break;
            ++b;
        }
    }
    cursor.endEditBlock();
}

QString highlightDocument(QTextDocument *document, const Theme::Tokens &tokens,
                          const QString &languageHint) {
    if (!document) return QString();
    QVector<QTextBlock> blocks;
    for (QTextBlock b = document->begin(); b.isValid(); b = b.next()) blocks.append(b);
    if (blocks.isEmpty()) return QString();
    const QString code = document->toPlainText();
    const QString lang = detectLanguage(languageHint, code);
    if (lang.isEmpty()) return QString();
    highlightBlocks(blocks, lang, tokens);
    return lang;
}

} // namespace syntax
