#include "spellcheck.h"

#include "confighistory.h"
#include "theme.h"

#include <QFile>
#include <QSettings>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>

#include <algorithm>
#include <array>

static void ensureSpellResources() { Q_INIT_RESOURCE(hermes); }

namespace {

const QString kPersonalKey = QStringLiteral("spellcheck/personal");
const QString kEnabledKey = QStringLiteral("spellcheck/enabled");

QSet<QString> parseWordList(const QString &text) {
    QSet<QString> out;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i).trimmed();
        if (line.isEmpty()) continue;
        // Hunspell dictionaries start with a count line and carry flags after /.
        if (i == 0 && !line.isEmpty() && line.at(0).isDigit()) {
            bool numeric = true;
            for (const QChar c : line) if (!c.isDigit()) { numeric = false; break; }
            if (numeric) continue;
        }
        const int slash = line.indexOf(QLatin1Char('/'));
        if (slash >= 0) line = line.left(slash);
        const int tab = line.indexOf(QLatin1Char('\t'));
        if (tab >= 0) line = line.left(tab);
        line = line.trimmed().toLower();
        if (line.size() < 2 || line.size() > 48) continue;
        bool ok = true;
        for (const QChar c : line) {
            if (c.unicode() > 127 || !(c.isLetter() || c == QLatin1Char('\'') || c == QLatin1Char('-'))) {
                ok = false;
                break;
            }
        }
        if (ok) out.insert(line);
    }
    return out;
}

const QSet<QString> &bundledDictionary() {
    static const QSet<QString> dict = []() {
        ensureSpellResources();
        QFile f(QStringLiteral(":/dict/en_US.txt"));
        if (!f.open(QIODevice::ReadOnly)) return QSet<QString>();
        return parseWordList(QString::fromUtf8(f.readAll()));
    }();
    return dict;
}

const QStringList &bundledSorted() {
    static const QStringList list = []() {
        QStringList l = bundledDictionary().values();
        std::sort(l.begin(), l.end());
        return l;
    }();
    return list;
}

bool isWordChar(QChar c, bool allowApostrophe) {
    if (c.unicode() > 127) return false;
    return c.isLetter() || (allowApostrophe && c == QLatin1Char('\''));
}

bool validWordShape(const QString &w) {
    if (w.size() < 3) return false;
    int letters = 0;
    for (int i = 0; i < w.size(); ++i) {
        const QChar c = w.at(i);
        if (isWordChar(c, false)) { ++letters; continue; }
        if (c == QLatin1Char('\'') && i > 0 && i + 1 < w.size()
            && w.at(i - 1).isLetter() && w.at(i + 1).isLetter())
            continue;
        return false;
    }
    return letters >= 3;
}

QString caseAdjust(const QString &input, const QString &suggestion) {
    if (input.isEmpty() || suggestion.isEmpty()) return suggestion;
    bool anyUpper = false;
    bool allUpper = true;
    for (const QChar c : input) {
        if (c.isLetter()) {
            if (c.isUpper()) anyUpper = true;
            else allUpper = false;
        }
    }
    if (anyUpper && allUpper) return suggestion.toUpper();
    if (input.at(0).isUpper()) {
        QString out = suggestion;
        out[0] = out.at(0).toUpper();
        return out;
    }
    return suggestion;
}

// Optimal-string-alignment (Damerau-Levenshtein with adjacent transposition),
// bounded: returns maxDist + 1 as soon as the distance exceeds maxDist.
int editDistanceBounded(const QString &a, const QString &b, int maxDist) {
    const int n = a.size();
    const int m = b.size();
    if (qAbs(n - m) > maxDist) return maxDist + 1;
    if (n >= 64 || m >= 64) return maxDist + 1;
    std::array<int, 64> prevprev{}, prev{}, curr{};
    for (int j = 0; j <= m; ++j) prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        curr[0] = i;
        int rowMin = curr[0];
        for (int j = 1; j <= m; ++j) {
            const int cost = (a.at(i - 1) == b.at(j - 1)) ? 0 : 1;
            int val = qMin(qMin(prev[j] + 1, curr[j - 1] + 1), prev[j - 1] + cost);
            if (i > 1 && j > 1 && a.at(i - 1) == b.at(j - 2) && a.at(i - 2) == b.at(j - 1))
                val = qMin(val, prevprev[j - 2] + 1);
            curr[j] = val;
            rowMin = qMin(rowMin, val);
        }
        if (rowMin > maxDist) return maxDist + 1;
        prevprev = prev;
        prev = curr;
    }
    return prev[m];
}

QString sortedLetters(const QString &w) {
    QString s = w;
    std::sort(s.begin(), s.end());
    return s;
}

} // namespace

// ─── SpellChecker ──────────────────────────────────────────────────────────

SpellChecker::SpellChecker(QObject *parent) : QObject(parent) {
    m_dict = &bundledDictionary();
    m_source = QStringLiteral(":/dict/en_US.txt");

    const QByteArray overridePath = qgetenv("CONSIGLIO_SPELL_DICT");
    if (!overridePath.isEmpty()) {
        QFile f(QString::fromLocal8Bit(overridePath));
        if (f.open(QIODevice::ReadOnly)) {
            m_override = parseWordList(QString::fromUtf8(f.readAll()));
            m_dict = &m_override;
            m_source = QString::fromLocal8Bit(overridePath);
            QStringList sorted = m_override.values();
            std::sort(sorted.begin(), sorted.end());
            m_suggestionPool = sorted;
        }
    }
    if (m_suggestionPool.isEmpty()) m_suggestionPool = bundledSorted();

    loadPersonal();
    m_enabled = QSettings().value(kEnabledKey, true).toBool();
}

void SpellChecker::loadPersonal() {
    m_personal.clear();
    const QStringList saved = QSettings().value(kPersonalKey).toStringList();
    for (const QString &w : saved) {
        const QString clean = w.trimmed().toLower();
        if (!clean.isEmpty()) m_personal.insert(clean);
    }
}

bool SpellChecker::isKnown(const QString &word) const {
    const QString w = word.trimmed().toLower();
    if (w.isEmpty()) return true;
    if (m_personal.contains(w)) return true;
    return m_dict && m_dict->contains(w);
}

bool SpellChecker::isIgnored(const QString &word) const {
    return m_ignored.contains(word.trimmed().toLower());
}

bool SpellChecker::isMisspelled(const QString &word) const {
    const QString w = word.trimmed();
    if (!validWordShape(w)) return false;
    const QString lower = w.toLower();
    if (m_ignored.contains(lower)) return false;
    if (isKnown(lower)) return false;
    // Avoid false positives on contractions/possessives absent from the list.
    if (lower.contains(QLatin1Char('\''))) return false;
    return true;
}

void SpellChecker::ignoreWord(const QString &word) {
    const QString w = word.trimmed().toLower();
    if (!w.isEmpty()) m_ignored.insert(w);
}

void SpellChecker::addWord(const QString &word) {
    const QString w = word.trimmed().toLower();
    if (w.isEmpty()) return;
    m_personal.insert(w);
    m_ignored.remove(w);
    QSettings settings;
    QStringList list = settings.value(kPersonalKey).toStringList();
    bool present = false;
    for (const QString &x : list) if (x.trimmed().toLower() == w) { present = true; break; }
    if (!present) {
        QString error;
        if (!ConfigHistory::instance().settingsAboutToChange(&error)) {
            m_personal.remove(w);
            return;
        }
        list << w;
        list.sort();
        settings.setValue(kPersonalKey, list);
        settings.sync();
        ConfigHistory::instance().settingsChanged(
            QStringLiteral("Consiglio settings: spellcheck/personal += %1").arg(w));
    }
}

bool SpellChecker::setEnabled(bool enabled) {
    if (m_enabled == enabled) return true;
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) return false;
    m_enabled = enabled;
    QSettings().setValue(kEnabledKey, enabled);
    QSettings().sync();
    ConfigHistory::instance().settingsChanged(
        QStringLiteral("Consiglio settings: spellcheck/enabled -> %1").arg(enabled ? QStringLiteral("true")
                                                                                   : QStringLiteral("false")));
    return true;
}

QString SpellChecker::dictionarySource() const { return m_source; }

QStringList SpellChecker::suggestions(const QString &word, int limit) const {
    const QString input = word.trimmed();
    if (input.isEmpty() || limit <= 0) return {};
    const QString lower = input.toLower();
    const int maxDist = lower.size() >= 8 ? 3 : (lower.size() >= 4 ? 2 : 1);
    const QString inputLetters = sortedLetters(lower);

    struct Cand {
        int dist;
        int anagramPenalty;
        int prefixPenalty;
        QString word;
        bool operator<(const Cand &o) const {
            if (dist != o.dist) return dist < o.dist;
            if (anagramPenalty != o.anagramPenalty) return anagramPenalty < o.anagramPenalty;
            if (prefixPenalty != o.prefixPenalty) return prefixPenalty < o.prefixPenalty;
            return word < o.word;
        }
    };
    QVector<Cand> cands;
    auto consider = [&](const QString &candidate) {
        if (candidate == lower) return;
        if (qAbs(candidate.size() - lower.size()) > maxDist) return;
        const int d = editDistanceBounded(lower, candidate, maxDist);
        if (d > maxDist) return;
        int prefix = 0;
        const int lim = qMin(lower.size(), candidate.size());
        while (prefix < lim && lower.at(prefix) == candidate.at(prefix)) ++prefix;
        const int anagram = (candidate.size() == lower.size()
                             && sortedLetters(candidate) == inputLetters) ? 0 : 1;
        cands.append({d, anagram, -prefix, candidate});
    };
    for (const QString &candidate : m_suggestionPool) consider(candidate);
    for (const QString &candidate : m_personal) consider(candidate);

    std::sort(cands.begin(), cands.end());
    QStringList out;
    for (const Cand &c : cands) {
        const QString adjusted = caseAdjust(input, c.word);
        if (!out.contains(adjusted)) out << adjusted;
        if (out.size() >= limit) break;
    }
    return out;
}

QVector<SpellChecker::WordRef> SpellChecker::checkableWords(const QString &line) {
    QVector<WordRef> out;
    const int n = line.size();
    int i = 0;
    bool inCode = false;
    static const QString trimChars = QStringLiteral(".,;:!?()[]{}<>\"\u201c\u201d\u2018\u2019");
    while (i < n) {
        const QChar c = line.at(i);
        if (c == QLatin1Char('`')) { inCode = !inCode; ++i; continue; }
        if (c.isSpace()) { ++i; continue; }
        int s = i;
        while (i < n && !line.at(i).isSpace() && line.at(i) != QLatin1Char('`')) ++i;
        int e = i;
        if (inCode) continue;
        // A chunk containing trailing punctuation (e.g. "hello,") is checked as
        // the word; punctuation around the outside is stripped.
        while (s < e && trimChars.contains(line.at(s))) ++s;
        while (e > s && trimChars.contains(line.at(e - 1))) --e;
        if (e - s < 3) continue;
        const QString raw = line.mid(s, e - s);
        if (!validWordShape(raw)) continue;
        WordRef ref;
        ref.start = s;
        ref.length = e - s;
        ref.word = raw;
        out.append(ref);
    }
    return out;
}

SpellChecker::WordRef SpellChecker::wordAt(const QString &line, int position) {
    const QVector<WordRef> words = checkableWords(line);
    for (const WordRef &w : words) {
        if (position >= w.start && position <= w.start + w.length)
            return w;
    }
    return {};
}

// ─── SpellHighlighter ──────────────────────────────────────────────────────

SpellHighlighter::SpellHighlighter(QTextDocument *document, SpellChecker *checker, QObject *parent)
    : QSyntaxHighlighter(parent ? parent : static_cast<QObject *>(document)),
      m_checker(checker),
      m_errorColor(Theme::instance().tokens().danger) {
    setDocument(document);
}

void SpellHighlighter::setChecker(SpellChecker *checker) {
    m_checker = checker;
    rehighlight();
}

void SpellHighlighter::setEnabled(bool enabled) {
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    rehighlight();
}

void SpellHighlighter::setErrorColor(const QColor &color) {
    if (m_errorColor == color) return;
    m_errorColor = color;
    rehighlight();
}

void SpellHighlighter::highlightBlock(const QString &text) {
    const int prev = previousBlockState();
    bool inFence = prev == 1;
    const QString trimmed = text.trimmed();
    if (trimmed.startsWith(QLatin1String("```")) || trimmed.startsWith(QLatin1String("~~~"))) {
        // A fence marker line itself has no words to check; toggle the state.
        inFence = !inFence;
        setCurrentBlockState(inFence ? 1 : 0);
        return;
    }
    if (inFence) {
        setCurrentBlockState(1);
        return;
    }
    setCurrentBlockState(0);
    if (!m_enabled || !m_checker || !m_checker->isEnabled()) return;

    QTextCharFormat fmt;
    fmt.setUnderlineStyle(QTextCharFormat::WaveUnderline);
    fmt.setUnderlineColor(m_errorColor);
    const QVector<SpellChecker::WordRef> words = SpellChecker::checkableWords(text);
    for (const auto &w : words) {
        if (m_checker->isMisspelled(w.word)) setFormat(w.start, w.length, fmt);
    }
}

QVector<QPair<int, int>> SpellHighlighter::flaggedRanges(int blockNumber) const {
    QVector<QPair<int, int>> out;
    if (!document()) return out;
    const QTextBlock block = document()->findBlockByNumber(blockNumber);
    if (!block.isValid() || !block.layout()) return out;
    const auto formats = block.layout()->formats();
    for (const QTextLayout::FormatRange &r : formats) {
        if (r.format.underlineStyle() == QTextCharFormat::WaveUnderline)
            out.append({r.start, r.length});
    }
    return out;
}
