#pragma once

#include <QColor>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>
#include <QVector>

class QTextDocument;

// Offline, dependency-free spell checking support for the composer.
//
// Dictionary strategy:
//   - A compact bundled en_US word list lives in the Qt resource
//     (:/dict/en_US.txt), so the feature works out of the box on Linux, macOS
//     and Windows with no network and no external library.
//   - CONSIGLIO_SPELL_DICT can point at a plain word list (or a hunspell .dic)
//     to override the bundled dictionary — used by tests and by admins with a
//     larger/custom dictionary.
//   - Words added with "Add to Dictionary" persist in QSettings
//     (spellcheck/personal) and are loaded by every new SpellChecker, which
//     works inside the app's sandboxed settings directory too.
class SpellChecker : public QObject {
    Q_OBJECT
public:
    explicit SpellChecker(QObject *parent = nullptr);

    // True when the word is known (bundled/override dictionary or personal).
    // Comparison is case-insensitive; punctuation is not stripped here.
    bool isKnown(const QString &word) const;
    // True when the word is unknown, not ignored and not skipped (short/url/…).
    bool isMisspelled(const QString &word) const;

    // Case-aware, edit-distance-ordered suggestions (up to `limit`).
    QStringList suggestions(const QString &word, int limit = 5) const;
    void ignoreWord(const QString &word);
    bool isIgnored(const QString &word) const;
    void addWord(const QString &word);
    QStringList personalWords() const { return m_personal.values(); }

    bool isEnabled() const { return m_enabled; }
    // Returns false (and leaves the setting untouched) when blocked.
    bool setEnabled(bool enabled);
    // Update the live flag only; the caller persists it (Settings batch Save).
    void applyEnabled(bool enabled) { m_enabled = enabled; }
    QString dictionarySource() const;

    // Words in `line` that the highlighter should check. Skips inline `code`
    // spans, URLs, emails, paths, /commands, numbers and identifiers with
    // digits/underscores/other symbols, and very short tokens.
    struct WordRef {
        int start = 0;
        int length = 0;
        QString word;
    };
    static QVector<WordRef> checkableWords(const QString &line);
    static WordRef wordAt(const QString &line, int position);

private:
    void loadPersonal();
    QSet<QString> m_override;      // only when CONSIGLIO_SPELL_DICT is set
    const QSet<QString> *m_dict = nullptr; // shared bundled dictionary
    QSet<QString> m_personal;
    QSet<QString> m_ignored;
    bool m_enabled = true;
    QString m_source;
    QStringList m_suggestionPool;
};

// QSyntaxHighlighter attached to the composer document. It underlines unknown
// words with a red wave (theme danger color); it never edits the text.
class SpellHighlighter : public QSyntaxHighlighter {
    Q_OBJECT
public:
    SpellHighlighter(QTextDocument *document, SpellChecker *checker, QObject *parent = nullptr);

    void setChecker(SpellChecker *checker);
    SpellChecker *checker() const { return m_checker; }
    void setEnabled(bool enabled);
    bool isEnabled() const { return m_enabled; }
    void setErrorColor(const QColor &color);
    QColor errorColor() const { return m_errorColor; }
    // Re-run highlighting after dictionary/theme/ignored changes.
    void refresh() { rehighlight(); }
    // Misspelled ranges on a given block (used by the context menu and tests).
    QVector<QPair<int, int>> flaggedRanges(int blockNumber) const;

protected:
    void highlightBlock(const QString &text) override;

private:
    SpellChecker *m_checker = nullptr;
    bool m_enabled = true;
    QColor m_errorColor;
};
