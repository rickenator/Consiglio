#pragma once

#include "theme.h"

#include <QColor>
#include <QString>
#include <QStringList>
#include <QVector>

class QTextBlock;
class QTextDocument;

// Lightweight, dependency-free syntax highlighting for transcript code blocks
// and code-like tool output. The tokenizer produces byte-offset spans (no text
// is rewritten) so selection, copy, quote and export always see the exact
// original characters and whitespace.
namespace syntax {

enum class TokenKind {
    Plain,
    Keyword,
    String,
    Number,
    Comment,
    Type,
    Builtin,
    Function,
    Added,       // diff `+` line
    Removed,     // diff `-` line
    Hunk,        // diff `@@` / header line
    Punctuation
};

struct Token {
    int start = 0;      // offset in the source string (UTF-16 code units)
    int length = 0;
    TokenKind kind = TokenKind::Plain;
};

// Normalize a fence tag / language name ("py", "C++", "bash", …) to one of the
// supported ids. Returns an empty string for unknown or plain-text tags.
QString normalizeLanguage(const QString &tag);
// Normalize a fence tag; when the tag is missing/unknown, guess from the code
// content. Returns an empty string when the content should stay plain.
QString detectLanguage(const QString &tag, const QString &code);
// All supported normalized language ids.
QStringList languages();

QVector<Token> tokenize(const QString &language, const QString &code);

QColor colorFor(TokenKind kind, const Theme::Tokens &tokens);

// Apply token colors to a contiguous run of document blocks. Tokens are
// offsets into the block texts joined with '\n'. Existing character formats
// (font family, background) are preserved via mergeCharFormat.
void highlightBlocks(const QVector<QTextBlock> &blocks, const QString &language,
                     const Theme::Tokens &tokens);

// Convenience for plain-text tool output documents: detect the language from
// `languageHint`/content and color the whole document. Returns the detected
// language id (empty when left plain).
QString highlightDocument(QTextDocument *document, const Theme::Tokens &tokens,
                          const QString &languageHint = QString());

} // namespace syntax
