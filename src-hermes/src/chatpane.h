#pragma once

#include <QElapsedTimer>
#include <QFrame>
#include <QHash>
#include <QLabel>
#include <QSet>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#include "media.h"

#include <functional>

namespace ui { class Spinner; class ElidedLabel; }

// External-link helpers shared by the transcript. Only http/https/mailto URLs
// are ever handed to the system browser; tests can install an opener to
// capture URLs without launching a browser.
namespace ui {
bool isSafeExternalUrl(const QString &url);
bool openExternalUrl(const QString &url);
void setExternalUrlOpener(std::function<bool(const QUrl &)> opener);
}
class QGridLayout;
class QMenu;
class QSpacerItem;
class SpellChecker;
class SpellHighlighter;

// A single rendered conversation block. Kinds:
//   User     — right-aligned bubble (the prompt you sent); slash commands are
//              shown as a monospace command pill instead
//   Agent    — Hermes's answer: streams as plain text, then renders markdown
//   Thinking — collapsible reasoning stream
//   Tool     — a tool call: icon, title, status badge, collapsible output
//   Notice   — a centred one-line system note (restored, failed, updated…)
class ChatBlock : public QWidget {
    Q_OBJECT
public:
    enum Kind { User, Agent, Thinking, Tool, Notice };
    enum Level { Info, Success, Warning, Error };

    explicit ChatBlock(Kind kind, int chatPx = 16, int thinkingPx = 15,
                       int toolPx = 13, QWidget *parent = nullptr);
    ~ChatBlock() override;

    Kind kind() const;
    QString toolId() const;

    // Re-apply the per-kind font sizes (live restyle of an existing block).
    void applyFontSizes(int chatPx, int thinkingPx, int toolPx);
    // Re-apply theme colours/icons (after a light/dark switch).
    void restyle();

    // Append a streamed text delta to the block's body.
    void appendText(const QString &text);
    // Finalize: render accumulated agent/thinking text as markdown.
    void finalize();
    bool isFinalized() const { return m_finalized; }
    // Tool-specific updates.
    void setToolInfo(const QString &title, const QString &kind);
    void setToolStatus(const QString &status, const QString &output);
    QString toolStatus() const { return m_toolStatus; }
    bool isExpanded() const { return !m_collapsed; }
    void setExpanded(bool expanded);
    // Notice level.
    void setLevel(Level level);
    // Grow the thinking/agent body to fit its content (used while streaming).
    void resizeToFit();

    // Inline media: existing local files referenced by the text, plus images
    // carried over ACP. baseDir resolves relative paths against the workspace.
    void setMediaBaseDir(const QString &dir);
    void addMediaItem(const media::Item &item);
    int mediaCount() const;
    QList<MediaView *> mediaViews() const;

    QString plainText() const;
    // For Tool blocks: the captured output text (empty for other kinds).
    QString toolOutput() const;

    // Link helpers (rendered markdown anchors in the QTextEdit body).
    // viewportPos is in the body viewport's coordinates.
    QString linkAt(const QPoint &viewportPos) const;
    // Build the right-click link menu for `url`. The caller owns the menu.
    QMenu *linkContextMenu(const QString &url, QWidget *parent = nullptr);
    // Open a rendered link in the system browser (safe schemes only). Returns
    // true only when the URL was accepted and passed to the opener.
    bool openLink(const QString &url);

signals:
    // The user selected (or cleared) text in this block's body. `rect` is the
    // selection's bounding rectangle in ChatBlock coordinates.
    void textSelectionChanged(const QString &text, const QRect &rect);
    // A link context-menu action copied/quoted a link (ChatPane shows the
    // confirmation toast / inserts the quote).
    void linkCopied(const QString &url);
    void linkQuoted(const QString &url);

protected:
    void resizeEvent(QResizeEvent *e) override;
    bool eventFilter(QObject *obj, QEvent *event) override;

private:
    void build();
    void styleMarkdown();
    void applyToolSyntax();
    void fitBody(bool growOnly);
    void updateToggle();
    void updateBubbleWidth();
    void watchSelection();
    void reportSelection();
    void handleLinkHover(QMouseEvent *me);
    void clearLinkHover();
    void refreshInlineImages(bool force = false);
    void attachMediaReferences();
    void refreshMediaVisibility();

    Kind m_kind;
    int m_chatPx, m_thinkingPx, m_toolPx;
    QWidget *m_body = nullptr;        // QLabel (user/notice) or QTextEdit (others)
    QWidget *m_mediaStrip = nullptr;
    QVBoxLayout *m_mediaLayout = nullptr;
    QString m_mediaBaseDir;
    QSet<QString> m_mediaPaths;
    QSet<QString> m_inlineMediaPaths;
    int m_lastMediaWidth = 0;
    QFrame *m_card = nullptr;
    QLabel *m_icon = nullptr;
    QToolButton *m_toggleBtn = nullptr;
    QToolButton *m_copyBtn = nullptr;
    ui::ElidedLabel *m_toolTitle = nullptr;
    QLabel *m_badge = nullptr;
    QLabel *m_avatar = nullptr;
    QFrame *m_bubble = nullptr;
    QWidget *m_header = nullptr;
    QLabel *m_time = nullptr;
    bool m_collapsed = false;
    bool m_finalized = false;
    bool m_isCommand = false;
    Level m_level = Info;
    QString m_toolId;
    QString m_toolKind;
    QString m_toolStatus;
    QString m_accumulated;            // raw text accumulated during streaming
    int m_streamHeight = 0;           // fixed body height while streaming (only grows)
    QElapsedTimer m_started;
    int m_thoughtSecs = -1;
    QString m_lastSelectionText;
    QRect m_lastSelectionRect;

    // Link click/drag tracking (left button) and hover state.
    QPoint m_linkPressPos;
    QString m_linkPressAnchor;
    bool m_linkPressed = false;
    bool m_linkDragging = false;
    QString m_hoverAnchor;

    friend class ChatPane;
};

// The conversation pane: an optional banner, a scrollable column of
// ChatBlocks (or an empty state), and the composer. It owns the "active
// block" state machine that routes streamed ACP events into the right blocks
// in reading order (thinking → tool → thinking → … → answer).
class ChatPane : public QWidget {
    Q_OBJECT

public:
    explicit ChatPane(QWidget *parent = nullptr);
    ~ChatPane() override;

    // Apply per-balloon font sizes to every existing block (live restyle).
    void applyFontSizes(int chatPx, int thinkingPx, int toolPx);

    struct QuickAction {
        QString id;
        QString label;
        QString description;
        QString icon;
        QString shortcut;     // shown in the tooltip
        bool enabled = true;
    };
    // The empty state shown before the first message.
    void setEmptyState(const QString &title, const QString &subtitle,
                       const QList<QuickAction> &actions, bool spinner = false);

    struct BannerAction { QString id; QString label; bool primary = false; };
    // A persistent banner above the conversation (connection lost, setup
    // needed…). level: "info" | "warning" | "error".
    void showBanner(const QString &level, const QString &title, const QString &message,
                    const QList<BannerAction> &actions = {});
    void hideBanner();
    bool isBannerVisible() const;
    QString bannerTitle() const;

    // Composer availability (no session yet, disconnected…).
    void setComposerEnabled(bool enabled, const QString &placeholder = QString());
    void focusComposer();
    QString composerText() const;
    void setComposerText(const QString &text);
    // Composer rectangle mapped into an ancestor widget (for anchoring the
    // slash-command suggestion menu just above the composer).
    QRect composerGeometryIn(const QWidget *ancestor) const;
    // While the slash-command suggestion menu is open, the composer keeps
    // keyboard focus: Up/Down move the menu selection, Enter runs it, Esc
    // closes the menu (the typed text stays in the composer unchanged).
    void setCommandMenuActive(bool active);
    bool commandMenuActive() const { return m_commandMenuActive; }
    bool hasConversation() const;
    int blockCount() const;
    QList<ChatBlock *> blocks() const;

    // Offline composer spell check (squiggles, suggestions, personal words).
    SpellChecker *spellChecker() const { return m_spellChecker; }
    SpellHighlighter *spellHighlighter() const { return m_spellHighlighter; }
    // Build the composer right-click menu for a viewport position (suggestions,
    // Ignore, Add to Dictionary, edit actions, Check Spelling toggle). The
    // caller owns the returned menu; tests call this directly.
    QMenu *composerContextMenu(const QPoint &viewportPos, QWidget *parent = nullptr);

    // Selection action bubble (shown when transcript text is selected).
    bool isSelectionBubbleVisible() const;
    QWidget *selectionBubble() const { return m_selBubble; }
    QRect selectionBubbleBounds() const;   // bubble geometry in pane coordinates
    QRect selectedTextBounds() const { return m_selRect; }  // selection rect in pane coordinates
    QString selectedText() const { return m_selText; }

    // The quote/context block shown above the composer and sent with the next
    // prompt. Setting a new quote replaces the old one (single active quote).
    void setQuote(const QString &text, const QString &attribution);
    void clearQuote();
    bool hasQuote() const { return !m_quotedText.isEmpty(); }
    QString quoteText() const { return m_quotedText; }
    QString quoteAttribution() const { return m_quotedAttribution; }

signals:
    void promptSubmitted(const QString &text);
    // Emitted whenever the composer text changes (drives the slash-command
    // suggestion menu without taking focus away from the composer).
    void composerTextChanged(const QString &text);
    // Emitted when the user types "/" as the FIRST character of an empty
    // composer (kept for listeners; the slash itself is inserted as text).
    void slashCommandRequested();
    void commandMenuNavigate(int delta);
    void commandMenuTrigger();
    void commandMenuDismissed();
    // Reserved for an explicit file-system picker trigger: carries the cursor
    // column and whether the path is relative to cwd ("./"). MainWindow wires
    // this to the remote-aware FilePicker; no composer gesture emits it yet
    // because a slash inside prose deliberately stays plain text (#117), so
    // Phase 1 leaves the trigger for a later explicit action (e.g. a menu item).
    void filePathRequested(int column, bool relative);
    void stopRequested();
    void quickActionTriggered(const QString &id);
    void bannerActionTriggered(const QString &id);
    void commandsButtonClicked();
    void quoteChanged();

public slots:
    void appendUserMessage(const QString &text);
    void appendNotice(const QString &text, ChatBlock::Level level = ChatBlock::Info);
    // Insert `path` into the composer at `column` (where the "/" was typed),
    // replacing that character, then return focus to the composer. When
    // `replaceDot` is true the user typed "./" — the dot before the "/" is also
    // replaced (the whole "./" becomes the chosen path).
    void insertPathAt(int column, const QString &path, bool replaceDot = false);
    void appendAgentChunk(const QString &text);
    // Inline ACP image content blocks: attach to the active agent block, or to
    // the tool card with this id. Data is raw decoded image bytes.
    void appendAgentImage(const QByteArray &data, const QString &mimeType);
    void appendToolImage(const QString &id, const QByteArray &data, const QString &mimeType);
    // Resolve relative media references against this workspace directory.
    void setMediaBaseDir(const QString &dir);
    QString mediaBaseDir() const { return m_mediaBaseDir; }
    // Append a complete agent reply as its own visible block (e.g. the result
    // of /retry), finalized immediately.
    void appendAgentReply(const QString &text);
    void appendThoughtChunk(const QString &text);
    void addToolCall(const QString &id, const QString &title, const QString &kind);
    void updateToolCall(const QString &id, const QString &status, const QString &output);
    void finalizeTurn();
    void setBusy(bool busy, const QString &label = QString());
    void clearConversation();
    // Reconnect/session-restore replay. A resumed agent replays the session's
    // history before it answers session/resume; those updates are collected
    // here instead of being appended onto the already-rendered transcript, then
    // merged in finishRestoreReplay() without duplicating messages.
    bool isRestoringReplay() const { return m_replayActive; }
    void beginRestoreReplay();
    void appendRestoreReplayAgentChunk(const QString &text);
    void appendRestoreReplayThoughtChunk(const QString &text);
    void appendRestoreReplayToolCallStarted(const QString &id, const QString &title, const QString &kind);
    void appendRestoreReplayToolCallUpdated(const QString &id, const QString &status, const QString &output);
    void appendRestoreReplayUserChunk(const QString &text);
    void appendRestoreReplayAgentImage(const QByteArray &data, const QString &mimeType);
    void appendRestoreReplayToolImage(const QString &id, const QByteArray &data, const QString &mimeType);
    void finishRestoreReplay();
    void cancelRestoreReplay();
    // Remove the last `count` user/assistant exchanges from the transcript
    // (what Hermes /undo drops server-side). Returns how many were removed.
    int undoExchanges(int count);

protected:
    void resizeEvent(QResizeEvent *e) override;
    bool eventFilter(QObject *obj, QEvent *event) override;

private:
    void setupUI();
    void updateCompactEmpty();
    void applyEmptyLayout();
    void addBlock(ChatBlock *block);
    ChatBlock *activeBlock(ChatBlock::Kind kind);
    void closeActiveBlocks();
    void scrollToBottom();
    void submit();
    void updateComposerHeight();
    void updateSendButton();
    void updateEmptyVisibility();
    void restyle();
    void showSelectionBubble(const QString &text, const QRect &rectInPane,
                             const QString &attribution, ChatBlock *block);
    void hideSelectionBubble();
    void addSelectionToChat();
    void copySelection();
    void showLinkCopiedToast();
    void quoteLink(const QString &url);
    void updateQuoteUi();
    QString outgoingPrompt(const QString &typed) const;

    QFrame *m_banner = nullptr;
    QLabel *m_bannerIcon = nullptr;
    QLabel *m_bannerTitle = nullptr;
    QLabel *m_bannerText = nullptr;
    QWidget *m_bannerActions = nullptr;
    QString m_bannerLevel;

    QScrollArea *m_scroll = nullptr;
    QWidget *m_host = nullptr;
    QWidget *m_column = nullptr;
    QVBoxLayout *m_layout = nullptr;

    QWidget *m_empty = nullptr;
    QVBoxLayout *m_emptyPageLayout = nullptr;
    QVBoxLayout *m_emptyLayout = nullptr;
    QLabel *m_emptyLogo = nullptr;
    ui::Spinner *m_emptySpinner = nullptr;
    QLabel *m_emptyTitle = nullptr;
    QLabel *m_emptySubtitle = nullptr;
    QWidget *m_emptyActions = nullptr;
    QGridLayout *m_emptyGrid = nullptr;
    QSpacerItem *m_emptySpacer1 = nullptr;
    QSpacerItem *m_emptySpacer2 = nullptr;
    QList<QWidget *> m_emptyActionButtons;
    bool m_emptyCompact = false;
    bool m_emptyNarrow = false;
    bool m_emptySpinnerWanted = false;
    bool m_emptySubtitleWanted = false;
    QList<QuickAction> m_quickActions;

    int m_chatPx = 16;
    int m_thinkingPx = 15;
    int m_toolPx = 13;

    QFrame *m_composerCard = nullptr;
    QPlainTextEdit *m_input = nullptr;
    bool m_commandMenuActive = false;
    ui::ElidedLabel *m_inputPlaceholder = nullptr;   // drawn ourselves: reliable across styles/platforms
    void updatePlaceholder();

    // Quote/context block above the composer.
    QFrame *m_quoteBar = nullptr;
    QLabel *m_quoteIcon = nullptr;
    QLabel *m_quoteAttribution = nullptr;
    ui::ElidedLabel *m_quotePreview = nullptr;
    QToolButton *m_quoteRemoveBtn = nullptr;
    QString m_quotedText;
    QString m_quotedAttribution;
    QString m_lastSubmittedTyped;
    QString m_lastSubmittedPrompt;

    // Floating selection action bubble.
    QFrame *m_selBubble = nullptr;
    QPushButton *m_selQuoteBtn = nullptr;
    QPushButton *m_selCopyBtn = nullptr;
    QString m_selText;
    QString m_selAttribution;
    QRect m_selRect;
    QPointer<ChatBlock> m_selBlock;
    QLabel *m_linkToast = nullptr;     // transient "Link copied" confirmation
    QTimer *m_linkToastTimer = nullptr;
    QToolButton *m_sendBtn = nullptr;
    QToolButton *m_commandsBtn = nullptr;
    SpellChecker *m_spellChecker = nullptr;
    SpellHighlighter *m_spellHighlighter = nullptr;
    ui::ElidedLabel *m_hint = nullptr;
    ui::Spinner *m_spinner = nullptr;
    QLabel *m_busyLabel = nullptr;
    QString m_busyText;
    QTimer *m_busyTimer = nullptr;
    QElapsedTimer m_busyClock;
    bool m_busy = false;
    bool m_composerEnabled = true;
    QString m_placeholder;
    QStringList m_history;            // sent prompts, for Up/Down recall
    int m_historyPos = -1;
    QWidget *m_stackEmptyPage = nullptr;
    QStackedWidget *m_stack = nullptr;

    ChatBlock *m_activeThinking = nullptr;
    ChatBlock *m_activeAgent = nullptr;
    QHash<QString, ChatBlock *> m_toolBlocks = {};

    // One replayed transcript item: a user bubble, assistant answer, collapsed
    // reasoning block, or tool-call card. Tool fields carry the card's state.
    struct ReplayMessage {
        enum Kind { User, Agent, Thinking, Tool };
        Kind kind = User;
        QString text;
        QString toolId;
        QString toolKind;
        QString toolStatus;
        QString toolOutput;
        QList<media::Item> images;
    };
    bool m_replayActive = false;
    QString m_replayAgent;
    QString m_replayThought;
    QList<media::Item> m_replayAgentImages;
    QList<ReplayMessage> m_replayMessages;
    QString m_mediaBaseDir;
    void flushReplayAgent();
    void flushReplayThought();

    // Sticky auto-scroll: while a turn is streaming we pin the viewport to the
    // bottom so new text appears at the bottom of the panel. If the user scrolls
    // UP to read, we stop yanking them (m_followingBottom = false) and resume
    // following only when they return to the bottom or start a new turn.
    bool m_followingBottom = true;
};
