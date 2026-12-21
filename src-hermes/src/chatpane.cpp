#include "chatpane.h"

#include "spellcheck.h"
#include "syntax.h"
#include "theme.h"
#include "uiutil.h"

#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QStyle>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextFrame>
#include <QTextLayout>
#include <QTextTable>
#include <QtMath>

namespace {

QString timestamp() {
    return QDateTime::currentDateTime().toString(QStringLiteral("h:mm AP"));
}

Theme &theme() { return Theme::instance(); }

QString monoFamily() {
    static const QString family = []() {
        const QStringList installed = QFontDatabase().families();
        for (const char *f : {"JetBrains Mono", "Fira Code", "Cascadia Code", "SF Mono", "Menlo",
                              "Consolas", "DejaVu Sans Mono", "Liberation Mono"}) {
            if (installed.contains(QString::fromLatin1(f), Qt::CaseInsensitive)) return QString::fromLatin1(f);
        }
        return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    }();
    return family;
}

QFont sizedFont(int px, bool mono = false) {
    QFont f = QApplication::font();
    if (mono) f.setFamily(monoFamily());
    f.setPixelSize(qMax(8, qRound(px * theme().scale())));
    return f;
}

void repolish(QWidget *w) {
    w->style()->unpolish(w);
    w->style()->polish(w);
    w->update();
}

QString toolIcon(const QString &kind) {
    static const QHash<QString, QString> icons = {
        {"execute", "square-terminal"}, {"read", "file-text"}, {"edit", "pencil"},
        {"delete", "trash-2"}, {"move", "folder"}, {"search", "search"}, {"fetch", "download"},
        {"think", "brain"}, {"switch_mode", "toggle-left"},
    };
    return icons.value(kind, QStringLiteral("wrench"));
}

QString statusLabel(const QString &status) {
    if (status == "pending") return QObject::tr("Pending");
    if (status == "in_progress") return QObject::tr("Running");
    if (status == "completed") return QObject::tr("Done");
    if (status == "failed") return QObject::tr("Failed");
    if (status.isEmpty()) return QString();
    QString s = status;
    s.replace('_', ' ');
    s[0] = s.at(0).toUpper();
    return s;
}

} // namespace

// ─── External links ────────────────────────────────────────────────────────
namespace {
std::function<bool(const QUrl &)> &externalUrlOpener() {
    static std::function<bool(const QUrl &)> opener;
    return opener;
}
} // namespace

namespace ui {
bool isSafeExternalUrl(const QString &url) {
    const QString trimmed = url.trimmed();
    if (trimmed.isEmpty() || trimmed != url) return false;
    for (const QChar c : trimmed) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f) return false;
    }
    const QUrl u(trimmed, QUrl::TolerantMode);
    if (!u.isValid()) return false;
    const QString scheme = u.scheme().toLower();
    if (scheme == QLatin1String("http") || scheme == QLatin1String("https"))
        return !u.host().isEmpty();
    if (scheme == QLatin1String("mailto"))
        return !u.path().trimmed().isEmpty();
    return false;
}

bool openExternalUrl(const QString &url) {
    if (!isSafeExternalUrl(url)) return false;
    const QUrl target(url);
    auto &opener = externalUrlOpener();
    if (opener) return opener(target);
    return QDesktopServices::openUrl(target);
}

void setExternalUrlOpener(std::function<bool(const QUrl &)> opener) {
    externalUrlOpener() = std::move(opener);
}
} // namespace ui

namespace {
// A QTextEdit used as a read-only, auto-height text block.
QTextEdit *makeBody(const QString &objectName, QWidget *parent) {
    auto *body = new QTextEdit(parent);
    body->setObjectName(objectName);
    body->setReadOnly(true);
    body->setFrameShape(QFrame::NoFrame);
    body->setLineWrapMode(QTextEdit::WidgetWidth);
    body->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    body->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Selectable text without Qt's built-in link handling: ChatBlock owns
    // click/hover/context-menu behaviour so only safe schemes ever open.
    body->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    body->setContextMenuPolicy(Qt::DefaultContextMenu);
    body->document()->setDocumentMargin(0);
    body->viewport()->setAutoFillBackground(false);
    body->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    return body;
}

} // namespace
static QString preserveLineBreaks(const QString &md);

// ─── ChatBlock ─────────────────────────────────────────────────────────────

ChatBlock::ChatBlock(Kind kind, int chatPx, int thinkingPx, int toolPx, QWidget *parent)
    : QWidget(parent), m_kind(kind), m_chatPx(chatPx), m_thinkingPx(thinkingPx), m_toolPx(toolPx) {
    m_started.start();
    build();
    restyle();
}

ChatBlock::~ChatBlock() = default;

ChatBlock::Kind ChatBlock::kind() const { return m_kind; }
QString ChatBlock::toolId() const { return m_toolId; }

void ChatBlock::build() {
    auto &t = theme();
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(t.px(6));

    switch (m_kind) {
        case User: {
            auto *row = new QHBoxLayout();
            row->setContentsMargins(0, 0, 0, 0);
            row->addStretch(1);
            auto *col = new QVBoxLayout();
            col->setSpacing(t.px(4));
            m_bubble = new QFrame(this);
            m_bubble->setObjectName("userBubble");
            auto *bl = new QHBoxLayout(m_bubble);
            bl->setContentsMargins(t.px(14), t.px(9), t.px(14), t.px(9));
            bl->setSpacing(t.px(8));
            m_icon = new QLabel(m_bubble);
            m_icon->setVisible(false);
            bl->addWidget(m_icon, 0, Qt::AlignTop);
            auto *label = new QLabel(m_bubble);
            label->setObjectName("userBubbleText");
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
            label->setOpenExternalLinks(false);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
            label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            bl->addWidget(label, 1);
            m_body = label;
            col->addWidget(m_bubble, 0, Qt::AlignRight);
            m_time = new QLabel(timestamp(), this);
            m_time->setObjectName("blockTime");
            col->addWidget(m_time, 0, Qt::AlignRight);
            row->addLayout(col);
            outer->addLayout(row);
            break;
        }

        case Agent: {
            m_header = new QWidget(this);
            auto *header = new QHBoxLayout(m_header);
            header->setContentsMargins(0, 0, 0, 0);
            header->setSpacing(t.px(8));
            m_avatar = new QLabel(m_header);
            m_avatar->setFixedSize(t.px(22), t.px(22));
            header->addWidget(m_avatar);
            auto *author = new QLabel(tr("Hermes"), m_header);
            author->setObjectName("blockAuthor");
            header->addWidget(author);
            m_time = new QLabel(timestamp(), m_header);
            m_time->setObjectName("blockTime");
            header->addWidget(m_time);
            header->addStretch(1);
            m_copyBtn = ui::iconButton("copy", tr("Copy response"), m_header, "blockAction", 15);
            m_copyBtn->setVisible(false);
            header->addWidget(m_copyBtn);
            outer->addWidget(m_header);
            connect(m_copyBtn, &QToolButton::clicked, this, [this]() {
                QApplication::clipboard()->setText(m_accumulated);
                m_copyBtn->setIcon(theme().icon("check", theme().tokens().success));
                m_copyBtn->setToolTip(tr("Copied"));
                QTimer::singleShot(1400, m_copyBtn, [this]() {
                    m_copyBtn->setIcon(theme().icon("copy"));
                    m_copyBtn->setToolTip(tr("Copy response"));
                });
            });

            auto *bodyRow = new QHBoxLayout();
            bodyRow->setContentsMargins(t.px(30), 0, 0, 0);
            auto *body = makeBody("agentBody", this);
            body->setAccessibleName(tr("Hermes response"));
            bodyRow->addWidget(body);
            outer->addLayout(bodyRow);
            m_body = body;
            m_mediaStrip = new QWidget(this);
            m_mediaStrip->setObjectName(QStringLiteral("mediaStrip"));
            m_mediaLayout = new QVBoxLayout(m_mediaStrip);
            m_mediaLayout->setContentsMargins(t.px(30), 0, 0, 0);
            m_mediaLayout->setSpacing(t.px(8));
            m_mediaStrip->setVisible(false);
            outer->addWidget(m_mediaStrip);
            break;
        }

        case Thinking: {
            auto *headerRow = new QHBoxLayout();
            headerRow->setContentsMargins(t.px(30), 0, 0, 0);
            m_toggleBtn = new QToolButton(this);
            m_toggleBtn->setObjectName("blockToggle");
            m_toggleBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            m_toggleBtn->setCursor(Qt::PointingHandCursor);
            m_toggleBtn->setText(tr("Thinking…"));
            headerRow->addWidget(m_toggleBtn);
            headerRow->addStretch(1);
            outer->addLayout(headerRow);

            auto *cardRow = new QHBoxLayout();
            cardRow->setContentsMargins(t.px(36), 0, 0, 0);
            m_card = new QFrame(this);
            m_card->setObjectName("thinkingCard");
            auto *cl = new QVBoxLayout(m_card);
            cl->setContentsMargins(t.px(12), t.px(2), 0, t.px(2));
            auto *body = makeBody("thinkingBody", m_card);
            body->setAccessibleName(tr("Hermes reasoning"));
            cl->addWidget(body);
            cardRow->addWidget(m_card);
            outer->addLayout(cardRow);
            m_body = body;
            connect(m_toggleBtn, &QToolButton::clicked, this, [this]() { setExpanded(m_collapsed); });
            updateToggle();
            break;
        }

        case Tool: {
            auto *cardRow = new QHBoxLayout();
            cardRow->setContentsMargins(t.px(30), 0, 0, 0);
            m_card = new QFrame(this);
            m_card->setObjectName("toolCard");
            auto *cl = new QVBoxLayout(m_card);
            cl->setContentsMargins(0, 0, 0, 0);
            cl->setSpacing(0);
            m_header = new QWidget(m_card);
            m_header->setCursor(Qt::PointingHandCursor);
            m_header->installEventFilter(this);
            auto *hl = new QHBoxLayout(m_header);
            hl->setContentsMargins(t.px(10), t.px(7), t.px(6), t.px(7));
            hl->setSpacing(t.px(8));
            m_icon = new QLabel(m_header);
            hl->addWidget(m_icon);
            m_toolTitle = new ui::ElidedLabel(m_header, Qt::ElideMiddle);
            m_toolTitle->setObjectName("toolTitle");
            hl->addWidget(m_toolTitle, 1);
            m_badge = new QLabel(m_header);
            m_badge->setObjectName("statusBadge");
            m_badge->setVisible(false);
            hl->addWidget(m_badge);
            m_toggleBtn = ui::iconButton("chevron-right", tr("Show output"), m_header, "blockAction", 14);
            hl->addWidget(m_toggleBtn);
            cl->addWidget(m_header);
            auto *body = new QTextEdit(m_card);
            body->setObjectName("toolBody");
            body->setReadOnly(true);
            body->setFrameShape(QFrame::NoFrame);
            body->setLineWrapMode(QTextEdit::WidgetWidth);
            body->setAccessibleName(tr("Tool output"));
            body->setMaximumHeight(t.px(280));
            body->setVisible(false);
            cl->addWidget(body);
            m_mediaStrip = new QWidget(m_card);
            m_mediaStrip->setObjectName(QStringLiteral("mediaStrip"));
            m_mediaLayout = new QVBoxLayout(m_mediaStrip);
            m_mediaLayout->setContentsMargins(t.px(8), 0, t.px(8), t.px(6));
            m_mediaLayout->setSpacing(t.px(8));
            m_mediaStrip->setVisible(false);
            cl->addWidget(m_mediaStrip);
            cardRow->addWidget(m_card);
            outer->addLayout(cardRow);
            m_body = body;
            m_collapsed = true;
            connect(m_toggleBtn, &QToolButton::clicked, this, [this]() { setExpanded(m_collapsed); });
            break;
        }

        case Notice: {
            auto *row = new QHBoxLayout();
            row->setContentsMargins(0, t.px(2), 0, t.px(2));
            row->setSpacing(t.px(6));
            row->addStretch(1);
            m_icon = new QLabel(this);
            row->addWidget(m_icon);
            auto *label = new QLabel(this);
            label->setObjectName("noticeText");
            label->setWordWrap(true);
            label->setTextFormat(Qt::PlainText);
            label->setOpenExternalLinks(false);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
            row->addWidget(label, 0);
            row->addStretch(1);
            outer->addLayout(row);
            m_body = label;
            break;
        }
    }
    applyFontSizes(m_chatPx, m_thinkingPx, m_toolPx);
    watchSelection();
}

void ChatBlock::watchSelection() {
    if (!m_body) return;
    if (auto *te = qobject_cast<QTextEdit *>(m_body)) {
        te->viewport()->installEventFilter(this);
        te->installEventFilter(this);
        connect(te, &QTextEdit::selectionChanged, this, [this]() { reportSelection(); });
    } else if (m_body->inherits("QLabel")) {
        m_body->installEventFilter(this);
    }
}

QString ChatBlock::linkAt(const QPoint &viewportPos) const {
    if (auto *te = qobject_cast<QTextEdit *>(m_body))
        return te->anchorAt(viewportPos);
    return QString();
}

bool ChatBlock::openLink(const QString &url) {
    return ui::openExternalUrl(url);
}

void ChatBlock::handleLinkHover(QMouseEvent *me) {
    auto *te = qobject_cast<QTextEdit *>(m_body);
    if (!te) return;
    const QString anchor = te->anchorAt(me->pos());
    if (anchor.isEmpty()) {
        clearLinkHover();
        return;
    }
    QWidget *vp = te->viewport();
    if (m_hoverAnchor != anchor) {
        m_hoverAnchor = anchor;
        vp->setToolTip(anchor);
    }
    if (vp->cursor().shape() != Qt::PointingHandCursor)
        vp->setCursor(Qt::PointingHandCursor);
}

void ChatBlock::clearLinkHover() {
    if (m_hoverAnchor.isEmpty()) return;
    m_hoverAnchor.clear();
    auto *te = qobject_cast<QTextEdit *>(m_body);
    if (!te) return;
    te->viewport()->setToolTip(QString());
    te->viewport()->unsetCursor();
}

QMenu *ChatBlock::linkContextMenu(const QString &url, QWidget *parent) {
    auto *menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("linkContextMenu"));
    menu->setAccessibleName(tr("Link actions"));
    const bool safe = ui::isSafeExternalUrl(url);

    QAction *open = menu->addAction(tr("Open Link in Browser"));
    open->setData(QStringLiteral("linkOpen"));
    open->setEnabled(safe);
    open->setToolTip(safe ? tr("Open this link in your default browser")
                          : tr("Only http, https and mailto links can be opened in the browser"));
    open->setStatusTip(open->toolTip());
    open->setWhatsThis(open->toolTip());
    connect(open, &QAction::triggered, this, [this, url]() { openLink(url); });

    QAction *copy = menu->addAction(tr("Copy Link Address"));
    copy->setData(QStringLiteral("linkCopy"));
    copy->setToolTip(tr("Copy the link address to the clipboard"));
    copy->setStatusTip(copy->toolTip());
    copy->setWhatsThis(copy->toolTip());
    connect(copy, &QAction::triggered, this, [this, url]() {
        QApplication::clipboard()->setText(url);
        emit linkCopied(url);
    });

    QAction *quote = menu->addAction(tr("Add link to chat"));
    quote->setData(QStringLiteral("linkQuote"));
    quote->setToolTip(tr("Add this link to your message as a quote"));
    quote->setStatusTip(quote->toolTip());
    quote->setWhatsThis(quote->toolTip());
    connect(quote, &QAction::triggered, this, [this, url]() { emit linkQuoted(url); });

    auto *te = qobject_cast<QTextEdit *>(m_body);
    const bool hasSel = te && te->textCursor().hasSelection();
    if (te) {
        menu->addSeparator();
        QAction *copySel = menu->addAction(tr("Copy"));
        copySel->setData(QStringLiteral("copySelection"));
        copySel->setEnabled(hasSel);
        copySel->setToolTip(tr("Copy the selected text"));
        copySel->setStatusTip(copySel->toolTip());
        copySel->setWhatsThis(copySel->toolTip());
        connect(copySel, &QAction::triggered, te, [te]() {
            QString text = te->textCursor().selectedText();
            text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            text.replace(QChar::LineSeparator, QLatin1Char('\n'));
            QApplication::clipboard()->setText(text);
        });
    }
    return menu;
}

void ChatBlock::reportSelection() {
    QString text;
    QRect rect;
    if (auto *te = qobject_cast<QTextEdit *>(m_body)) {
        const QTextCursor c = te->textCursor();
        if (c.hasSelection()) {
            text = c.selectedText();
            text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
            text.replace(QChar::LineSeparator, QLatin1Char('\n'));
            const int start = c.selectionStart();
            const int end = c.selectionEnd();
            QTextCursor cs(te->document());
            cs.setPosition(start);
            QTextCursor ce(te->document());
            ce.setPosition(end);
            const QRect r1 = te->cursorRect(cs);
            const QRect r2 = te->cursorRect(ce);
            QRect vr;
            if (qAbs(r1.top() - r2.top()) <= r1.height()) {
                const int l = qMin(r1.left(), r2.left());
                const int rr = qMax(r1.left() + 2, r2.left());
                vr = QRect(l, r1.top(), qMax(2, rr - l), qMax(r1.height(), 4));
            } else {
                const int l = qMin(r1.left(), r2.left());
                const int rr = qMax(r1.left() + te->fontMetrics().averageCharWidth(), r2.left());
                const int top = qMin(r1.top(), r2.top());
                const int bottom = qMax(r1.bottom(), r2.bottom());
                vr = QRect(l, top, qMax(2, rr - l), qMax(4, bottom - top));
            }
            rect = QRect(te->viewport()->mapTo(this, vr.topLeft()), vr.size());
            if (!text.isEmpty() && rect.width() < 2) rect.setWidth(2);
        }
    } else if (auto *label = qobject_cast<QLabel *>(m_body)) {
        const QString sel = label->selectedText();
        if (!sel.isEmpty()) {
            text = sel;
            const int start = label->selectionStart();
            const int end = start + sel.size();
            const QString full = label->text();
            QTextLayout layout(full, label->font());
            QTextOption opt;
            opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            opt.setAlignment(label->alignment());
            layout.setTextOption(opt);
            layout.beginLayout();
            qreal y = 0;
            const int wrapW = qMax(1, label->contentsRect().width());
            for (;;) {
                QTextLine line = layout.createLine();
                if (!line.isValid()) break;
                line.setLineWidth(wrapW);
                line.setPosition(QPointF(0, y));
                y += line.height();
            }
            layout.endLayout();
            const QTextLine l1 = layout.lineForTextPosition(qBound(0, start, full.size()));
            const QTextLine l2 = layout.lineForTextPosition(qBound(0, end, full.size()));
            if (l1.isValid()) {
                const qreal x1 = l1.cursorToX(qBound(l1.textStart(), start, l1.textStart() + l1.textLength()));
                const qreal x2 = l2.isValid()
                    ? l2.cursorToX(qBound(l2.textStart(), end, l2.textStart() + l2.textLength()))
                    : x1;
                QRectF r;
                if (l2.isValid() && l2.lineNumber() == l1.lineNumber()) {
                    r = QRectF(QPointF(qMin(x1, x2), l1.y()),
                               QPointF(qMax(x1, x2), l1.y() + l1.height()));
                } else {
                    const qreal bottom = l2.isValid() ? l2.y() + l2.height() : l1.y() + l1.height();
                    r = QRectF(QPointF(qMin(x1, qreal(0)), l1.y()),
                               QPointF(qMax(x2, qreal(wrapW)), bottom));
                }
                const QRect ir = r.toAlignedRect();
                rect = QRect(label->mapTo(this, label->contentsRect().topLeft() + ir.topLeft()),
                             ir.size());
            }
        }
    }
    if (text == m_lastSelectionText && rect == m_lastSelectionRect) return;
    m_lastSelectionText = text;
    m_lastSelectionRect = rect;
    emit textSelectionChanged(text, rect);
}

bool ChatBlock::eventFilter(QObject *obj, QEvent *event) {
    if (obj == m_header && m_kind == Tool && event->type() == QEvent::MouseButtonRelease) {
        auto *me = static_cast<QMouseEvent *>(event);
        if (me->button() == Qt::LeftButton) setExpanded(m_collapsed);
        return true;
    }
    auto *bodyEdit = qobject_cast<QTextEdit *>(m_body);
    const bool isViewport = bodyEdit && obj == bodyEdit->viewport();
    const bool isBody = m_body && (obj == m_body || isViewport);
    if (isBody && bodyEdit) {
        auto viewportPos = [&](const QPoint &p) {
            return obj == bodyEdit ? bodyEdit->viewport()->mapFrom(bodyEdit, p) : p;
        };
        if (event->type() == QEvent::Leave) {
            clearLinkHover();
        } else if (event->type() == QEvent::MouseButtonPress) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton) {
                const QPoint vp = viewportPos(me->pos());
                m_linkPressed = true;
                m_linkDragging = false;
                m_linkPressPos = vp;
                m_linkPressAnchor = bodyEdit->anchorAt(vp);
            }
        } else if (event->type() == QEvent::MouseMove) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->buttons() & Qt::LeftButton) {
                const QPoint vp = viewportPos(me->pos());
                if (m_linkPressed
                    && (vp - m_linkPressPos).manhattanLength() >= QApplication::startDragDistance())
                    m_linkDragging = true;
                reportSelection();
            } else {
                handleLinkHover(me);
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() == Qt::LeftButton && m_linkPressed) {
                const QPoint vp = viewportPos(me->pos());
                if ((vp - m_linkPressPos).manhattanLength() >= QApplication::startDragDistance())
                    m_linkDragging = true;
                const QString anchor = bodyEdit->anchorAt(vp);
                const bool suppress = m_linkDragging || bodyEdit->textCursor().hasSelection();
                if (!suppress && !anchor.isEmpty() && anchor == m_linkPressAnchor)
                    openLink(anchor);
                m_linkPressed = false;
                m_linkDragging = false;
                m_linkPressAnchor.clear();
            }
            reportSelection();
        } else if (event->type() == QEvent::MouseButtonDblClick) {
            reportSelection();
        } else if (event->type() == QEvent::ContextMenu) {
            auto *ce = static_cast<QContextMenuEvent *>(event);
            const QPoint vp = viewportPos(ce->pos());
            const QString anchor = bodyEdit->anchorAt(vp);
            if (!anchor.isEmpty()) {
                QMenu *menu = linkContextMenu(anchor, bodyEdit);
                connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
                menu->popup(ce->globalPos());
                return true;
            }
            return false; // ordinary QTextEdit selection/copy menu
        }
    } else if (m_body && obj == m_body && event->type() == QEvent::MouseButtonRelease) {
        reportSelection();
    }
    return QWidget::eventFilter(obj, event);
}

void ChatBlock::setExpanded(bool expanded) {
    if (m_kind != Thinking && m_kind != Tool) return;
    m_collapsed = !expanded;
    if (m_kind == Thinking) m_card->setVisible(expanded);
    else {
        m_body->setVisible(expanded);
        refreshMediaVisibility();
    }
    updateToggle();
    if (expanded && m_kind == Thinking) fitBody(false);
}

void ChatBlock::updateToggle() {
    auto &t = theme();
    if (!m_toggleBtn) return;
    if (m_kind == Thinking) {
        m_toggleBtn->setIcon(t.icon(m_collapsed ? "chevron-right" : "chevron-down"));
        m_toggleBtn->setIconSize(QSize(t.px(14), t.px(14)));
        QString text;
        if (!m_finalized) text = tr("Thinking…");
        else if (m_thoughtSecs >= 1) text = tr("Thought for %1 s").arg(m_thoughtSecs);
        else text = tr("Thoughts");
        m_toggleBtn->setText(text);
        ui::describe(m_toggleBtn, text, m_collapsed ? tr("Show reasoning") : tr("Hide reasoning"));
    } else if (m_kind == Tool) {
        m_toggleBtn->setIcon(t.icon(m_collapsed ? "chevron-right" : "chevron-down"));
        ui::describe(m_toggleBtn, m_collapsed ? tr("Show output") : tr("Hide output"));
    }
}

void ChatBlock::restyle() {
    auto &t = theme();
    const auto &tk = t.tokens();
    if (m_avatar) m_avatar->setPixmap(QIcon(QStringLiteral(":/logo.svg")).pixmap(m_avatar->size()));
    if (m_copyBtn) m_copyBtn->setIcon(t.icon("copy"));
    if (m_kind == User && m_isCommand && m_icon) {
        m_icon->setPixmap(t.pixmap("square-terminal", t.px(15), tk.accent));
    }
    if (m_kind == Tool && m_icon) m_icon->setPixmap(t.pixmap(toolIcon(m_toolKind), t.px(15), tk.textMuted));
    if (m_kind == Notice && m_icon) {
        QString icon = "info";
        QColor c = tk.textMuted;
        if (m_level == Success) { icon = "circle-check"; c = tk.success; }
        else if (m_level == Warning) { icon = "triangle-alert"; c = tk.warning; }
        else if (m_level == Error) { icon = "circle-alert"; c = tk.danger; }
        m_icon->setPixmap(t.pixmap(icon, t.px(14), c));
    }
    updateToggle();
    for (QWidget *w : findChildren<QWidget *>()) {
        if (w->property("state").isValid() || w->property("level").isValid()) repolish(w);
    }
    if (m_kind == Tool) applyToolSyntax();
    for (MediaView *mv : mediaViews()) mv->restyle();
    if (m_finalized && (m_kind == Agent || m_kind == Thinking)) {
        static_cast<QTextEdit *>(m_body)->document()->setMarkdown(preserveLineBreaks(m_accumulated),
                                                                  QTextDocument::MarkdownDialectGitHub);
        styleMarkdown();
        if (m_kind == Agent) refreshInlineImages(true);
        fitBody(false);
    }
}

void ChatBlock::setLevel(Level level) {
    m_level = level;
    if (m_body) {
        static const char *names[] = {"info", "success", "warning", "error"};
        m_body->setProperty("level", QString::fromLatin1(names[level]));
        repolish(m_body);
    }
    restyle();
}

void ChatBlock::appendText(const QString &text) {
    m_accumulated += text;
    if (m_kind == User) {
        auto *label = static_cast<QLabel *>(m_body);
        const QString trimmed = m_accumulated.trimmed();
        const bool command = trimmed.startsWith('/') && !trimmed.contains('\n');
        if (command != m_isCommand) {
            m_isCommand = command;
            m_bubble->setObjectName(command ? "commandPill" : "userBubble");
            label->setObjectName(command ? "commandPillText" : "userBubbleText");
            m_icon->setVisible(command);
            repolish(m_bubble);
            repolish(label);
            restyle();
            applyFontSizes(m_chatPx, m_thinkingPx, m_toolPx);
        }
        label->setText(m_accumulated);
        label->setAccessibleName(command ? tr("Command %1").arg(trimmed) : tr("Your message"));
        updateBubbleWidth();
    } else if (m_kind == Notice) {
        static_cast<QLabel *>(m_body)->setText(m_accumulated);
    } else if (m_kind == Tool) {
        // Tool blocks don't stream text; appendText sets the title.
        m_toolTitle->setFullText(m_accumulated.trimmed());
    } else {
        auto *body = static_cast<QTextEdit *>(m_body);
        // Append the delta at the end rather than replacing the whole document:
        // cheaper, and it doesn't disturb the layout of text already on screen.
        QTextCursor c(body->document());
        c.movePosition(QTextCursor::End);
        c.insertText(text);
        resizeToFit(); // grow to fit while streaming so it isn't clipped
    }
}

void ChatBlock::fitBody(bool growOnly) {
    if (m_kind != Thinking && m_kind != Agent) return;
    auto *body = static_cast<QTextEdit *>(m_body);
    const int width = body->viewport()->width() > 0 ? body->viewport()->width() : body->width();
    body->document()->setTextWidth(qMax(50, width));
    const int h = qCeil(body->document()->size().height()) + body->frameWidth() * 2 + 2;
    if (growOnly) {
        // While streaming, the fixed height only ever GROWS. A fresh measurement
        // can dip below the previous one (re-layout, partial lines), and letting
        // it shrink is what makes the panel jump up and down.
        m_streamHeight = qMax(m_streamHeight, qMax(h, theme().px(20)));
        body->setFixedHeight(m_streamHeight);
    } else {
        m_streamHeight = 0;
        body->setFixedHeight(qMax(h, theme().px(20)));
    }
}

void ChatBlock::resizeToFit() { fitBody(true); }

// A word-wrapped QLabel picks a narrow "pleasant" width on its own; give the
// bubble its natural width (up to 78% of the column) so short and medium
// messages stay on one line and long ones wrap at a readable measure.
void ChatBlock::updateBubbleWidth() {
    if (m_kind != User || !m_bubble || width() <= 0) return;
    auto *label = static_cast<QLabel *>(m_body);
    const int maxBubble = qMax(theme().px(200), int(width() * 0.78));
    m_bubble->setMaximumWidth(maxBubble);
    const QMargins bm = m_bubble->layout() ? m_bubble->layout()->contentsMargins() : QMargins();
    int chrome = bm.left() + bm.right();
    if (m_icon && m_isCommand) chrome += m_icon->sizeHint().width() + (m_bubble->layout() ? m_bubble->layout()->spacing() : 0);
    const QFontMetrics fm(label->font());
    int natural = 0;
    for (const QString &line : m_accumulated.split(QLatin1Char('\n'))) natural = qMax(natural, fm.horizontalAdvance(line));
    label->setMinimumWidth(qMin(natural + 4, qMax(theme().px(60), maxBubble - chrome)));
}

void ChatBlock::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    if (m_kind == User && m_bubble) updateBubbleWidth();
    if (m_kind == Agent || m_kind == Thinking) {
        // A width change reflows the text: re-measure (a reflow may shrink).
        QTimer::singleShot(0, this, [this]() {
            if (m_kind == Agent && m_finalized) refreshInlineImages();
            fitBody(false);
        });
    }
}

void ChatBlock::styleMarkdown() {
    auto *body = static_cast<QTextEdit *>(m_body);
    QTextDocument *doc = body->document();
    const auto &tk = theme().tokens();
    const QString mono = monoFamily();
    QTextCursor edit(doc);
    edit.beginEditBlock();
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        QTextBlockFormat bf = b.blockFormat();
        const bool code = bf.hasProperty(QTextFormat::BlockCodeFence) || bf.nonBreakableLines();
        QTextCursor bc(b);
        const bool inTable = bc.currentTable() != nullptr;
        if (inTable) {
            // No paragraph margins inside cells (they misalign header rows).
            bf.setTopMargin(0);
            bf.setBottomMargin(0);
            bc.setBlockFormat(bf);
        } else if (code) {
            bf.setBackground(tk.code);
            bf.setLeftMargin(theme().px(10));
            bf.setRightMargin(theme().px(10));
            bc.setBlockFormat(bf);
        } else if (bf.headingLevel() == 0) {
            bf.setLineHeight(135, QTextBlockFormat::ProportionalHeight);
            if (bf.bottomMargin() < theme().px(6)) bf.setBottomMargin(theme().px(6));
            bc.setBlockFormat(bf);
        }
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            QTextCharFormat cf = f.charFormat();
            QTextCursor fc(doc);
            fc.setPosition(f.position());
            fc.setPosition(f.position() + f.length(), QTextCursor::KeepAnchor);
            if (cf.fontFixedPitch() || code) {
                cf.setFontFamily(mono);
                cf.clearProperty(QTextFormat::FontPointSize);
                if (!code) cf.setBackground(tk.code);
                fc.setCharFormat(cf);
            } else if (cf.isAnchor()) {
                cf.setForeground(tk.accent);
                cf.setFontUnderline(true);
                fc.setCharFormat(cf);
            }
        }
    }
    for (QTextFrame *frame : doc->rootFrame()->childFrames()) {
        if (auto *table = qobject_cast<QTextTable *>(frame)) {
            QTextTableFormat tf = table->format();
            tf.setBorder(1);
            tf.setBorderBrush(tk.borderStrong);
            tf.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            tf.setCellSpacing(0);
            tf.setCellPadding(theme().px(6));
            tf.setBorderCollapse(true);
            table->setFormat(tf);
            for (int r = 0; r < table->rows(); ++r) {
                for (int c = 0; c < table->columns(); ++c) {
                    QTextTableCell cell = table->cellAt(r, c);
                    // Qt's markdown importer can leave an empty paragraph at the
                    // top of the first cell; drop empty blocks in cells with text.
                    for (int pass = 0; pass < 4; ++pass) {
                        QTextBlock first = cell.firstCursorPosition().block();
                        if (first.text().isEmpty() && first.next().isValid()
                            && first.next().position() < cell.lastCursorPosition().position() + 1
                            && cell.lastCursorPosition().block() != first) {
                            QTextCursor del(first);
                            del.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
                            del.removeSelectedText();
                        } else break;
                    }
                    if (r == 0) {
                        QTextCursor hc = cell.firstCursorPosition();
                        hc.setPosition(cell.lastCursorPosition().position(), QTextCursor::KeepAnchor);
                        QTextCharFormat bold;
                        bold.setFontWeight(QFont::DemiBold);
                        hc.mergeCharFormat(bold);
                    }
                    QTextCharFormat cf = cell.format();
                    cf.setVerticalAlignment(QTextCharFormat::AlignMiddle);
                    if (r == 0) cf.setBackground(tk.code);
                    cell.setFormat(cf);
                }
            }
        }
    }
    edit.endEditBlock();

    // Syntax-highlight contiguous fenced code runs. Only foreground colours
    // (and italic comments) are merged; the document text, whitespace, font
    // family/background and table formatting are left untouched so selection,
    // copy, quote and export see the exact original code.
    QVector<QTextBlock> codeRun;
    QString fenceTag;
    auto flushCodeRun = [&]() {
        if (codeRun.isEmpty()) return;
        QString joined;
        for (int i = 0; i < codeRun.size(); ++i) {
            if (i > 0) joined += QLatin1Char('\n');
            joined += codeRun.at(i).text();
        }
        const QString lang = syntax::detectLanguage(fenceTag, joined);
        if (!lang.isEmpty()) syntax::highlightBlocks(codeRun, lang, tk);
        codeRun.clear();
        fenceTag.clear();
    };
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        const QTextBlockFormat bf = b.blockFormat();
        const bool code = bf.hasProperty(QTextFormat::BlockCodeFence) || bf.nonBreakableLines();
        if (code) {
            const QString blockTag = bf.property(QTextFormat::BlockCodeLanguage).toString().trimmed();
            // Qt's markdown importer leaves adjacent fenced code blocks as
            // contiguous code-formatted blocks; start a new run when the fence
            // language changes so each block is lexed with its own grammar.
            if (!codeRun.isEmpty() && !fenceTag.isEmpty() && !blockTag.isEmpty()
                && blockTag != fenceTag)
                flushCodeRun();
            if (fenceTag.isEmpty() && !blockTag.isEmpty()) fenceTag = blockTag;
            codeRun.append(b);
        } else {
            flushCodeRun();
        }
    }
    flushCodeRun();
}

// Hermes's own command replies (and many model answers) use single newlines
// as line breaks; CommonMark would join them into one paragraph. Keep them,
// except inside code fences and tables.
static QString preserveLineBreaks(const QString &md) {
    const QStringList lines = md.split(QLatin1Char('\n'));
    QStringList out;
    bool fence = false;
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines[i];
        const QString t = line.trimmed();
        if (t.startsWith(QLatin1String("```")) || t.startsWith(QLatin1String("~~~"))) { fence = !fence; out << line; continue; }
        const QString next = i + 1 < lines.size() ? lines[i + 1].trimmed() : QString();
        if (!fence && !t.isEmpty() && !next.isEmpty() && !t.startsWith(QLatin1Char('|')) && !next.startsWith(QLatin1Char('|'))
            && !t.startsWith(QLatin1Char('#')) && !next.startsWith(QLatin1String("```")) && !line.endsWith(QLatin1String("  "))
            && !line.endsWith(QLatin1Char('\\')))
            line += QStringLiteral("  ");
        out << line;
    }
    return out.join(QLatin1Char('\n'));
}

void ChatBlock::finalize() {
    if (m_finalized) return;
    m_finalized = true;
    if (m_kind == Agent || m_kind == Thinking) {
        if (m_kind == Thinking) m_thoughtSecs = int(m_started.elapsed() / 1000);
        auto *body = static_cast<QTextEdit *>(m_body);
        body->document()->setMarkdown(preserveLineBreaks(m_accumulated), QTextDocument::MarkdownDialectGitHub);
        styleMarkdown();
        if (m_kind == Agent) {
            refreshInlineImages(true);
            attachMediaReferences();
        }
        // Size the body to its content. This is a one-time settle at turn end, so
        // unlike the grow-only streaming path it may shrink to the true height.
        fitBody(false);
        if (m_copyBtn) m_copyBtn->setVisible(!m_accumulated.trimmed().isEmpty());
        updateToggle();
    }
    // NOTE: thinking is intentionally NOT collapsed here — it persists until the
    // next round so the user can read the reasoning. The toggle still works.
}

void ChatBlock::setMediaBaseDir(const QString &dir) {
    m_mediaBaseDir = dir;
}

void ChatBlock::addMediaItem(const media::Item &item) {
    if (!m_mediaStrip || !m_mediaLayout || item.kind == media::Kind::None) return;
    if (m_mediaStrip->findChildren<MediaView *>(QString(), Qt::FindDirectChildrenOnly).size() >= 8) return;
    if (item.source == media::Item::File) {
        if (m_mediaPaths.contains(item.path)) return;
        m_mediaPaths.insert(item.path);
    }
    auto *view = new MediaView(item, m_mediaStrip);
    m_mediaLayout->addWidget(view);
    refreshMediaVisibility();
    if (m_kind != Tool) updateGeometry();
}

int ChatBlock::mediaCount() const {
    if (!m_mediaStrip) return 0;
    return m_mediaStrip->findChildren<MediaView *>(QString(), Qt::FindDirectChildrenOnly).size();
}

QList<MediaView *> ChatBlock::mediaViews() const {
    if (!m_mediaStrip) return {};
    return m_mediaStrip->findChildren<MediaView *>(QString(), Qt::FindDirectChildrenOnly);
}

void ChatBlock::refreshMediaVisibility() {
    if (!m_mediaStrip) return;
    const bool has = mediaCount() > 0;
    const bool visible = has && (m_kind != Tool || !m_collapsed);
    m_mediaStrip->setVisible(visible);
    if (visible) updateGeometry();
}

void ChatBlock::refreshInlineImages(bool force) {
    if (m_kind != Agent || !m_body) return;
    auto *body = qobject_cast<QTextEdit *>(m_body);
    if (!body) return;
    QTextDocument *doc = body->document();
    struct ImgFrag { int pos; int len; QString src; };
    QList<ImgFrag> frags;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            const QTextCharFormat cf = f.charFormat();
            if (cf.isImageFormat()) frags.append({f.position(), f.length(), cf.toImageFormat().name()});
        }
    }
    const int bodyW = body->viewport()->width() > 0 ? body->viewport()->width() : theme().px(640);
    const int availW = qMax(theme().px(120), qMin(bodyW, theme().px(720)));
    if (!force && availW == m_lastMediaWidth) return;
    m_lastMediaWidth = availW;
    if (frags.isEmpty()) return;
    const int maxH = theme().px(420);
    QTextCursor edit(doc);
    edit.beginEditBlock();
    for (const ImgFrag &f : frags) {
        QString path;
        QImage img;
        if (!f.src.isEmpty()) {
            path = media::resolveLocalPath(f.src, m_mediaBaseDir);
            if (!path.isEmpty() && media::kindForPath(path) == media::Kind::Image)
                img = media::loadImage(path, availW, maxH);
        }
        if (img.isNull()) {
            img = media::placeholderImage(qMin(availW, theme().px(260)));
        } else if (!path.isEmpty()) {
            m_inlineMediaPaths.insert(path);
        }
        const QImage scaled = (img.width() > availW || img.height() > maxH)
            ? img.scaled(availW, maxH, Qt::KeepAspectRatio, Qt::SmoothTransformation) : img;
        doc->addResource(QTextDocument::ImageResource, QUrl(f.src), scaled);
        if (!path.isEmpty())
            doc->addResource(QTextDocument::ImageResource, QUrl::fromLocalFile(path), scaled);
        QTextImageFormat fmt;
        // Locate the fragment's image format again and resize it to the scaled tile.
        QTextCursor fc(doc);
        fc.setPosition(f.pos);
        fc.setPosition(f.pos + f.len, QTextCursor::KeepAnchor);
        if (fc.charFormat().isImageFormat()) {
            fmt = fc.charFormat().toImageFormat();
            fmt.setWidth(scaled.width());
            fmt.setHeight(scaled.height());
            fc.setCharFormat(fmt);
        }
    }
    edit.endEditBlock();
}

void ChatBlock::attachMediaReferences() {
    if (!m_mediaStrip) return;
    const QString text = (m_kind == Tool) ? toolOutput() : m_accumulated;
    if (text.isEmpty()) return;
    const QList<media::Item> items = media::references(text, m_mediaBaseDir, 8);
    for (const media::Item &item : items) {
        if (m_kind == Agent && m_inlineMediaPaths.contains(item.path)) continue;
        addMediaItem(item);
    }
}

void ChatBlock::setToolInfo(const QString &title, const QString &kind) {
    m_toolKind = kind;
    m_accumulated = title;
    if (m_toolTitle) m_toolTitle->setFullText(title.trimmed().isEmpty() ? tr("Tool call") : title.trimmed());
    setAccessibleName(tr("Tool call: %1").arg(title));
    restyle();
}

void ChatBlock::setToolStatus(const QString &status, const QString &output) {
    if (m_kind != Tool) return;
    m_toolStatus = status;
    auto *body = static_cast<QTextEdit *>(m_body);
    if (!output.isEmpty()) body->setPlainText(output);
    applyToolSyntax();
    attachMediaReferences();
    const QString label = statusLabel(status);
    m_badge->setText(label);
    m_badge->setVisible(!label.isEmpty());
    m_badge->setProperty("state", status);
    m_card->setProperty("state", status);
    repolish(m_badge);
    repolish(m_card);
    // Failures open up so the error is visible; successes stay compact.
    if (status == "failed" && !output.isEmpty() && m_collapsed) setExpanded(true);
}

QString ChatBlock::plainText() const { return m_accumulated; }

void ChatBlock::applyToolSyntax() {
    if (m_kind != Tool || !m_body) return;
    auto *body = qobject_cast<QTextEdit *>(m_body);
    if (!body || body->document()->isEmpty()) return;
    // Prefer a language implied by a filename in the tool title, then fall
    // back to content heuristics (JSON/diff/shell/code). Unknown stays plain.
    QString hint;
    static const QRegularExpression extRe(QStringLiteral("\\.([A-Za-z0-9]+)\\b"));
    auto it = extRe.globalMatch(m_accumulated);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString lang = syntax::normalizeLanguage(m.captured(1));
        if (!lang.isEmpty()) { hint = lang; break; }
    }
    syntax::highlightDocument(body->document(), theme().tokens(), hint);
}

QString ChatBlock::toolOutput() const {
    if (m_kind != Tool || !m_body) return QString();
    auto *body = qobject_cast<QTextEdit *>(m_body);
    return body ? body->toPlainText() : QString();
}

void ChatBlock::applyFontSizes(int chatPx, int thinkingPx, int toolPx) {
    m_chatPx = chatPx;
    m_thinkingPx = thinkingPx;
    m_toolPx = toolPx;
    switch (m_kind) {
        case User:
            m_body->setFont(sizedFont(m_isCommand ? qMax(10, chatPx - 2) : chatPx, m_isCommand));
            break;
        case Agent:
            m_body->setFont(sizedFont(chatPx));
            static_cast<QTextEdit *>(m_body)->document()->setDefaultFont(sizedFont(chatPx));
            break;
        case Thinking:
            m_body->setFont(sizedFont(thinkingPx));
            static_cast<QTextEdit *>(m_body)->document()->setDefaultFont(sizedFont(thinkingPx));
            break;
        case Tool:
            m_body->setFont(sizedFont(toolPx, true));
            if (m_toolTitle) m_toolTitle->setFont(sizedFont(toolPx, true));
            break;
        case Notice:
            break;
    }
    // Re-measure so a size change reflows the body height.
    if (m_kind == Agent || m_kind == Thinking) fitBody(false);
}

// ─── ChatPane ──────────────────────────────────────────────────────────────

ChatPane::ChatPane(QWidget *parent) : QWidget(parent) {
    setObjectName("chatPane");
    setupUI();
    connect(&Theme::instance(), &Theme::changed, this, &ChatPane::restyle);
    if (qApp) qApp->installEventFilter(this);
}

ChatPane::~ChatPane() {
    if (qApp) qApp->removeEventFilter(this);
}

void ChatPane::setupUI() {
    auto &t = theme();
    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    // ── Banner ──
    auto *bannerWrap = new QWidget(this);
    auto *bwl = new QHBoxLayout(bannerWrap);
    bwl->setContentsMargins(t.px(16), t.px(12), t.px(16), 0);
    m_banner = new QFrame(bannerWrap);
    m_banner->setObjectName("banner");
    m_banner->setAccessibleName(tr("Notification"));
    auto *bl = new QHBoxLayout(m_banner);
    bl->setContentsMargins(t.px(14), t.px(10), t.px(10), t.px(10));
    bl->setSpacing(t.px(10));
    m_bannerIcon = new QLabel(m_banner);
    bl->addWidget(m_bannerIcon, 0, Qt::AlignTop);
    auto *btext = new QVBoxLayout();
    btext->setSpacing(t.px(2));
    m_bannerTitle = new QLabel(m_banner);
    m_bannerTitle->setStyleSheet("font-weight: 600; background: transparent;");
    m_bannerText = new QLabel(m_banner);
    m_bannerText->setWordWrap(true);
    m_bannerText->setProperty("role", "muted");
    m_bannerText->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_bannerText->setStyleSheet("background: transparent;");
    btext->addWidget(m_bannerTitle);
    btext->addWidget(m_bannerText);
    bl->addLayout(btext, 1);
    m_bannerActions = new QWidget(m_banner);
    auto *bal = new QHBoxLayout(m_bannerActions);
    bal->setContentsMargins(0, 0, 0, 0);
    bal->setSpacing(t.px(6));
    bl->addWidget(m_bannerActions, 0, Qt::AlignVCenter);
    bwl->addWidget(m_banner);
    bannerWrap->setVisible(false);
    mainLayout->addWidget(bannerWrap);

    // ── Conversation / empty state ──
    m_stack = new QStackedWidget(this);

    // The welcome/empty state scrolls so every action card stays reachable at
    // small window sizes and larger UI scales (e.g. 720x480 at 120% zoom).
    auto *emptyScroll = new QScrollArea(m_stack);
    emptyScroll->setObjectName(QStringLiteral("emptyStateScroll"));
    emptyScroll->setWidgetResizable(true);
    emptyScroll->setFrameShape(QFrame::NoFrame);
    emptyScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    emptyScroll->setAccessibleName(tr("Welcome"));
    m_stackEmptyPage = new QWidget;
    m_stackEmptyPage->setObjectName("emptyState");
    auto *el = new QVBoxLayout(m_stackEmptyPage);
    m_emptyPageLayout = el;
    el->setContentsMargins(t.px(24), t.px(24), t.px(24), t.px(24));
    el->addStretch(3);
    m_empty = new QWidget(m_stackEmptyPage);
    m_empty->setObjectName("emptyState");
    m_empty->setMaximumWidth(t.px(620));
    auto *ec = new QVBoxLayout(m_empty);
    m_emptyLayout = ec;
    ec->setSpacing(t.px(10));
    ec->setContentsMargins(0, 0, 0, 0);
    auto *logoRow = new QHBoxLayout();
    m_emptyLogo = new QLabel(m_empty);
    m_emptyLogo->setFixedSize(t.px(56), t.px(56));
    m_emptyLogo->setAccessibleName(tr("Hermes logo"));
    m_emptySpinner = new ui::Spinner(m_empty, 22);
    m_emptySpinner->setVisible(false);
    logoRow->addStretch();
    logoRow->addWidget(m_emptyLogo);
    logoRow->addWidget(m_emptySpinner);
    logoRow->addStretch();
    ec->addLayout(logoRow);
    m_emptySpacer1 = new QSpacerItem(0, t.px(4), QSizePolicy::Minimum, QSizePolicy::Fixed);
    ec->addSpacerItem(m_emptySpacer1);
    m_emptyTitle = new QLabel(m_empty);
    m_emptyTitle->setObjectName("emptyTitle");
    m_emptyTitle->setAlignment(Qt::AlignCenter);
    m_emptyTitle->setWordWrap(true);
    ec->addWidget(m_emptyTitle);
    m_emptySubtitle = new QLabel(m_empty);
    m_emptySubtitle->setObjectName("emptySubtitle");
    m_emptySubtitle->setAlignment(Qt::AlignCenter);
    m_emptySubtitle->setWordWrap(true);
    ec->addWidget(m_emptySubtitle);
    m_emptySpacer2 = new QSpacerItem(0, t.px(14), QSizePolicy::Minimum, QSizePolicy::Fixed);
    ec->addSpacerItem(m_emptySpacer2);
    m_emptyActions = new QWidget(m_empty);
    ec->addWidget(m_emptyActions);
    auto *emptyRow = new QHBoxLayout();
    emptyRow->addStretch(1);
    emptyRow->addWidget(m_empty, 4);
    emptyRow->addStretch(1);
    el->addLayout(emptyRow);
    el->addStretch(4);
    emptyScroll->setWidget(m_stackEmptyPage);
    m_stack->addWidget(emptyScroll);

    m_scroll = new QScrollArea(m_stack);
    m_scroll->setObjectName("conversationScroll");
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setAccessibleName(tr("Conversation"));
    // Track the vertical scrollbar to make auto-scroll sticky: if the user scrolls
    // UP away from the bottom, stop pinning; if they return to the bottom, resume.
    connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        auto *vbar = m_scroll->verticalScrollBar();
        m_followingBottom = (value >= vbar->maximum() - 4); // small tolerance
        hideSelectionBubble();
    });
    connect(m_scroll->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int max) {
        if (m_followingBottom) m_scroll->verticalScrollBar()->setValue(max);
    });

    m_host = new QWidget(m_scroll);
    m_host->setObjectName("conversationHost");
    auto *hostRow = new QHBoxLayout(m_host);
    hostRow->setContentsMargins(t.px(24), t.px(20), t.px(24), t.px(20));
    hostRow->addStretch(0);
    m_column = new QWidget(m_host);
    m_column->setObjectName("conversationColumn");
    m_column->setMaximumWidth(t.px(860));
    m_column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    hostRow->addWidget(m_column, 1);
    hostRow->addStretch(0);
    m_layout = new QVBoxLayout(m_column);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(t.px(18));
    m_layout->addStretch(1);
    m_scroll->setWidget(m_host);
    m_stack->addWidget(m_scroll);
    mainLayout->addWidget(m_stack, 1);

    // ── Composer ──
    auto *composerArea = new QWidget(this);
    composerArea->setObjectName("composerArea");
    auto *ca = new QHBoxLayout(composerArea);
    ca->setContentsMargins(t.px(24), t.px(4), t.px(24), t.px(18));
    m_composerCard = new QFrame(composerArea);
    m_composerCard->setObjectName("composerCard");
    m_composerCard->setMaximumWidth(t.px(860));
    auto *cl = new QVBoxLayout(m_composerCard);
    cl->setContentsMargins(t.px(14), t.px(12), t.px(10), t.px(10));
    cl->setSpacing(t.px(8));

    // Quote/context block: shown above the input when transcript text is
    // quoted ("Add to chat"). Removable; sent with the next prompt.
    m_quoteBar = new QFrame(m_composerCard);
    m_quoteBar->setObjectName(QStringLiteral("composerQuote"));
    m_quoteBar->setVisible(false);
    m_quoteBar->setAccessibleName(tr("Quoted text"));
    auto *qbl = new QHBoxLayout(m_quoteBar);
    qbl->setContentsMargins(t.px(10), t.px(7), t.px(6), t.px(7));
    qbl->setSpacing(t.px(8));
    m_quoteIcon = new QLabel(m_quoteBar);
    m_quoteIcon->setFixedSize(t.px(16), t.px(16));
    m_quoteIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
    qbl->addWidget(m_quoteIcon, 0, Qt::AlignTop);
    auto *qcol = new QVBoxLayout();
    qcol->setContentsMargins(0, 0, 0, 0);
    qcol->setSpacing(t.px(1));
    m_quoteAttribution = new QLabel(tr("Quoted"), m_quoteBar);
    m_quoteAttribution->setObjectName(QStringLiteral("quoteAttribution"));
    m_quoteAttribution->setAttribute(Qt::WA_TransparentForMouseEvents);
    qcol->addWidget(m_quoteAttribution);
    m_quotePreview = new ui::ElidedLabel(m_quoteBar, Qt::ElideRight);
    m_quotePreview->setObjectName(QStringLiteral("quotePreview"));
    m_quotePreview->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_quotePreview->setAttribute(Qt::WA_TransparentForMouseEvents);
    qcol->addWidget(m_quotePreview);
    qbl->addLayout(qcol, 1);
    m_quoteRemoveBtn = ui::iconButton(QStringLiteral("x"), tr("Remove quoted text"), m_quoteBar,
                                      QStringLiteral("quoteRemove"), 14);
    m_quoteRemoveBtn->setFocusPolicy(Qt::TabFocus);
    qbl->addWidget(m_quoteRemoveBtn, 0, Qt::AlignVCenter);
    connect(m_quoteRemoveBtn, &QToolButton::clicked, this, [this]() { clearQuote(); });
    cl->addWidget(m_quoteBar);

    m_input = new QPlainTextEdit(m_composerCard);
    m_input->setObjectName("composerInput");
    m_input->setFrameShape(QFrame::NoFrame);
    m_input->setTabChangesFocus(true);
    m_input->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_input->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_input->document()->setDocumentMargin(0);
    m_input->installEventFilter(this); // "/" → palette or file picker; Enter → send
    m_placeholder = tr("Message Hermes…");
    m_inputPlaceholder = new ui::ElidedLabel(m_input->viewport(), Qt::ElideRight);
    m_inputPlaceholder->setObjectName("composerPlaceholder");
    m_inputPlaceholder->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_inputPlaceholder->move(0, 0);
    m_inputPlaceholder->setFullText(m_placeholder);
    connect(m_input, &QPlainTextEdit::textChanged, this, [this]() {
        updatePlaceholder();
        emit composerTextChanged(m_input->toPlainText());
    });
    m_input->viewport()->installEventFilter(this);
    m_input->setAccessibleName(tr("Message"));
    m_input->setAccessibleDescription(tr("Type a message. Enter sends, Shift+Enter adds a line, / opens commands. Right-click for spelling suggestions."));
    m_spellChecker = new SpellChecker(this);
    m_spellHighlighter = new SpellHighlighter(m_input->document(), m_spellChecker);
    cl->addWidget(m_input);

    auto *row = new QHBoxLayout();
    row->setSpacing(t.px(6));
    m_commandsBtn = ui::iconButton("command", ui::withShortcut(tr("Commands"), QKeySequence(Qt::CTRL | Qt::Key_K)),
                                   m_composerCard, "composerTool", 17);
    row->addWidget(m_commandsBtn);
    m_pathBtn = ui::iconButton("folder-open", tr("Insert file or folder path"),
                               m_composerCard, "composerTool", 17);
    row->addWidget(m_pathBtn);
    m_spinner = new ui::Spinner(m_composerCard, 14);
    m_spinner->setVisible(false);
    row->addWidget(m_spinner);
    m_busyLabel = new QLabel(m_composerCard);
    m_busyLabel->setObjectName("busyLabel");
    m_busyLabel->setVisible(false);
    row->addWidget(m_busyLabel);
    m_hint = new ui::ElidedLabel(m_composerCard, Qt::ElideRight);
    m_hint->setObjectName("composerHint");
    m_hint->setFullText(tr("Enter to send · Shift+Enter for a new line · / for commands"));
    m_hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    row->addWidget(m_hint, 1);
    m_sendBtn = new QToolButton(m_composerCard);
    m_sendBtn->setObjectName("sendButton");
    m_sendBtn->setCursor(Qt::PointingHandCursor);
    m_sendBtn->setFixedSize(t.px(32), t.px(32));
    m_sendBtn->setIconSize(QSize(t.px(18), t.px(18)));
    row->addWidget(m_sendBtn);
    cl->addLayout(row);
    ca->addStretch(0);
    ca->addWidget(m_composerCard, 1);
    ca->addStretch(0);
    mainLayout->addWidget(composerArea);

    connect(m_sendBtn, &QToolButton::clicked, this, [this]() {
        if (m_busy) emit stopRequested();
        else submit();
    });
    connect(m_commandsBtn, &QToolButton::clicked, this, &ChatPane::commandsButtonClicked);
    connect(m_pathBtn, &QToolButton::clicked, this, [this]() {
        if (m_input->isReadOnly()) return;
        emit filePathRequested(m_input->textCursor().position(), true);
    });

    // ── Selection action bubble (floating over the transcript) ──
    m_selBubble = new QFrame(this);
    m_selBubble->setObjectName(QStringLiteral("selectionBubble"));
    m_selBubble->setAccessibleName(tr("Selection actions"));
    m_selBubble->setVisible(false);
    auto *sbl = new QHBoxLayout(m_selBubble);
    sbl->setContentsMargins(t.px(4), t.px(4), t.px(4), t.px(4));
    sbl->setSpacing(t.px(2));
    m_selQuoteBtn = new QPushButton(tr("Add to chat"), m_selBubble);
    m_selQuoteBtn->setObjectName(QStringLiteral("selectionBubbleQuote"));
    m_selQuoteBtn->setProperty("primary", true);
    m_selQuoteBtn->setCursor(Qt::PointingHandCursor);
    m_selQuoteBtn->setFocusPolicy(Qt::NoFocus);
    m_selQuoteBtn->setIcon(t.icon(QStringLiteral("message-square-plus"), t.tokens().accent));
    m_selQuoteBtn->setIconSize(QSize(t.px(15), t.px(15)));
    m_selQuoteBtn->setMinimumHeight(t.px(34));
    ui::describe(m_selQuoteBtn, tr("Add to chat"),
                 tr("Quote the selected text in your message"));
    sbl->addWidget(m_selQuoteBtn);
    m_selCopyBtn = new QPushButton(tr("Copy"), m_selBubble);
    m_selCopyBtn->setObjectName(QStringLiteral("selectionBubbleCopy"));
    m_selCopyBtn->setCursor(Qt::PointingHandCursor);
    m_selCopyBtn->setFocusPolicy(Qt::NoFocus);
    m_selCopyBtn->setIcon(t.icon(QStringLiteral("copy")));
    m_selCopyBtn->setIconSize(QSize(t.px(15), t.px(15)));
    m_selCopyBtn->setMinimumHeight(t.px(34));
    ui::describe(m_selCopyBtn, tr("Copy"), tr("Copy the selected text"));
    sbl->addWidget(m_selCopyBtn);
    connect(m_selQuoteBtn, &QPushButton::clicked, this, [this]() { addSelectionToChat(); });
    connect(m_selCopyBtn, &QPushButton::clicked, this, [this]() { copySelection(); });

    // Transient confirmation shown when a link address is copied.
    m_linkToast = new QLabel(this);
    m_linkToast->setObjectName(QStringLiteral("linkCopiedToast"));
    m_linkToast->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_linkToast->setVisible(false);
    m_linkToastTimer = new QTimer(this);
    m_linkToastTimer->setSingleShot(true);
    m_linkToastTimer->setInterval(1600);
    connect(m_linkToastTimer, &QTimer::timeout, m_linkToast, &QWidget::hide);
    connect(m_input, &QPlainTextEdit::textChanged, this, [this]() {
        updateComposerHeight();
        updateSendButton();
    });

    m_busyTimer = new QTimer(this);
    m_busyTimer->setInterval(500);
    connect(m_busyTimer, &QTimer::timeout, this, [this]() {
        const qint64 s = m_busyClock.elapsed() / 1000;
        m_busyLabel->setText(tr("%1 · %2:%3 · Esc to stop")
                                 .arg(m_busyText)
                                 .arg(s / 60)
                                 .arg(s % 60, 2, 10, QLatin1Char('0')));
    });

    updateComposerHeight();
    updateSendButton();
    restyle();
    updateEmptyVisibility();
}

void ChatPane::restyle() {
    auto &t = theme();
    const auto &tk = t.tokens();
    m_emptyLogo->setPixmap(QIcon(QStringLiteral(":/logo.svg")).pixmap(m_emptyLogo->size()));
    m_commandsBtn->setIcon(t.icon("command"));
    m_pathBtn->setIcon(t.icon("folder-open"));
    if (m_quoteIcon) m_quoteIcon->setPixmap(t.pixmap(QStringLiteral("message-square-plus"), t.px(15), tk.accent));
    if (m_quoteRemoveBtn) m_quoteRemoveBtn->setIcon(t.icon(QStringLiteral("x")));
    if (m_selQuoteBtn) m_selQuoteBtn->setIcon(t.icon(QStringLiteral("message-square-plus"), tk.accent));
    if (m_selCopyBtn) m_selCopyBtn->setIcon(t.icon(QStringLiteral("copy")));
    if (m_spellHighlighter) m_spellHighlighter->setErrorColor(tk.danger);
    if (m_selBubble) repolish(m_selBubble);
    if (m_quoteBar) repolish(m_quoteBar);
    updateSendButton();
    if (!m_bannerLevel.isEmpty()) {
        const QString icon = m_bannerLevel == "error" ? "wifi-off"
                           : m_bannerLevel == "warning" ? "triangle-alert" : "info";
        const QColor c = m_bannerLevel == "error" ? tk.danger
                       : m_bannerLevel == "warning" ? tk.warning : tk.accent;
        m_bannerIcon->setPixmap(t.pixmap(icon, t.px(18), c));
        repolish(m_banner);
    }
    // Rebuild empty-state buttons (icons are theme-tinted).
    setEmptyState(m_emptyTitle->text(), m_emptySubtitle->text(), m_quickActions, m_emptySpinner->isVisible());
    for (ChatBlock *b : blocks()) b->restyle();
    repolish(m_composerCard);
}

void ChatPane::setEmptyState(const QString &title, const QString &subtitle,
                             const QList<QuickAction> &actions, bool spinner) {
    auto &t = theme();
    m_quickActions = actions;
    m_emptyTitle->setText(title);
    m_emptySubtitle->setText(subtitle);
    m_emptySubtitle->setVisible(!subtitle.isEmpty());
    m_emptySubtitleWanted = !subtitle.isEmpty();
    m_emptySpinnerWanted = spinner;
    m_emptyLogo->setVisible(!spinner && !m_emptyCompact);
    m_emptySubtitle->setVisible(m_emptySubtitleWanted && !m_emptyCompact);
    m_emptySpinner->setVisible(spinner);
    m_emptySpinner->setRunning(spinner);

    delete m_emptyActions->layout();
    for (QWidget *w : m_emptyActions->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
        w->deleteLater();
    }
    m_emptyActionButtons.clear();
    auto *grid = new QGridLayout(m_emptyActions);
    m_emptyGrid = grid;
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(t.px(10));
    grid->setVerticalSpacing(t.px(10));
    const int cols = actions.size() > 2 ? 2 : qMax(1, actions.size());
    for (int i = 0; i < actions.size(); ++i) {
        const auto &a = actions[i];
        auto *b = new QPushButton(m_emptyActions);
        b->setObjectName("emptyAction");
        b->setCursor(Qt::PointingHandCursor);
        // Icon · title (strong) over description (muted), as child labels so
        // the two lines get their own typography.
        auto *bl = new QHBoxLayout(b);
        bl->setContentsMargins(t.px(14), t.px(10), t.px(14), t.px(10));
        bl->setSpacing(t.px(12));
        auto *ic = new QLabel(b);
        ic->setPixmap(t.pixmap(a.icon, t.px(18), a.enabled ? t.tokens().accent : t.tokens().textFaint));
        ic->setAttribute(Qt::WA_TransparentForMouseEvents);
        ic->setProperty("themeIcon", a.icon);
        bl->addWidget(ic, 0, Qt::AlignVCenter);
        auto *col = new QVBoxLayout();
        col->setSpacing(t.px(1));
        auto *ttl = new ui::ElidedLabel(b, Qt::ElideRight);
        ttl->setObjectName("emptyActionTitle");
        ttl->setAttribute(Qt::WA_TransparentForMouseEvents);
        ttl->setFullText(a.label);
        col->addWidget(ttl);
        if (!a.description.isEmpty()) {
            auto *ds = new ui::ElidedLabel(b, Qt::ElideRight);
            ds->setObjectName("emptyActionText");
            ds->setAttribute(Qt::WA_TransparentForMouseEvents);
            ds->setFullText(a.description);
            col->addWidget(ds);
        }
        bl->addLayout(col, 1);
        b->setEnabled(a.enabled);
        for (QLabel *lab : b->findChildren<QLabel *>()) {
            lab->ensurePolished();
            if (!a.enabled) lab->setStyleSheet(QStringLiteral("color: %1;").arg(t.tokens().textFaint.name()));
        }
        b->setMinimumHeight(qMax(t.px(a.description.isEmpty() ? 44 : 58), bl->sizeHint().height()));
        b->setMinimumWidth(t.px(140));
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        b->setProperty("actionId", a.id);
        ui::describe(b, a.label, ui::withShortcut(a.description.isEmpty() ? a.label : a.description,
                                                  QKeySequence(a.shortcut)));
        connect(b, &QPushButton::clicked, this, [this, id = a.id]() { emit quickActionTriggered(id); });
        m_emptyActionButtons << b;
        grid->addWidget(b, i / cols, i % cols);
    }
    m_emptyCompact = height() > 0 && height() < t.px(380);
    m_emptyNarrow = width() > 0 && width() < t.px(420);
    applyEmptyLayout();
}

void ChatPane::showBanner(const QString &level, const QString &title, const QString &message,
                          const QList<BannerAction> &actions) {
    auto &t = theme();
    m_bannerLevel = level;
    m_banner->setProperty("level", level);
    m_bannerTitle->setText(title);
    m_bannerText->setText(message);
    m_bannerText->setVisible(!message.isEmpty());
    m_banner->setAccessibleDescription(title + QStringLiteral(". ") + message);
    for (QWidget *w : m_bannerActions->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
        w->deleteLater();
    }
    for (const auto &a : actions) {
        auto *b = new QPushButton(a.label, m_bannerActions);
        b->setCursor(Qt::PointingHandCursor);
        if (a.primary) b->setProperty("role", "primary");
        b->setProperty("actionId", a.id);
        ui::describe(b, a.label);
        connect(b, &QPushButton::clicked, this, [this, id = a.id]() { emit bannerActionTriggered(id); });
        m_bannerActions->layout()->addWidget(b);
    }
    Q_UNUSED(t);
    restyle();
    m_banner->parentWidget()->setVisible(true);
}

void ChatPane::hideBanner() {
    m_bannerLevel.clear();
    m_banner->parentWidget()->setVisible(false);
}

bool ChatPane::isBannerVisible() const { return !m_banner->parentWidget()->isHidden(); }
QString ChatPane::bannerTitle() const { return isBannerVisible() ? m_bannerTitle->text() : QString(); }

void ChatPane::setComposerEnabled(bool enabled, const QString &placeholder) {
    m_composerEnabled = enabled;
    m_input->setReadOnly(!enabled);
    m_inputPlaceholder->setFullText(placeholder.isEmpty() ? m_placeholder : placeholder);
    updatePlaceholder();
    m_composerCard->setProperty("enabled", enabled ? "true" : "false");
    repolish(m_composerCard);
    updateSendButton();
}

void ChatPane::updatePlaceholder() {
    if (!m_inputPlaceholder) return;
    m_inputPlaceholder->setVisible(m_input->document()->isEmpty());
    m_inputPlaceholder->resize(m_input->viewport()->width(), m_inputPlaceholder->sizeHint().height());
}

void ChatPane::focusComposer() { m_input->setFocus(); }
QString ChatPane::composerText() const { return m_input->toPlainText(); }
void ChatPane::setComposerText(const QString &text) {
    m_input->setPlainText(text);
    m_input->moveCursor(QTextCursor::End);
}

QRect ChatPane::composerGeometryIn(const QWidget *ancestor) const {
    if (!m_composerCard || !ancestor) return QRect();
    return QRect(m_composerCard->mapTo(ancestor, QPoint(0, 0)), m_composerCard->size());
}

void ChatPane::setCommandMenuActive(bool active) {
    m_commandMenuActive = active;
}

QList<ChatBlock *> ChatPane::blocks() const {
    QList<ChatBlock *> out;
    for (int i = 0; i < m_layout->count(); ++i) {
        if (auto *b = qobject_cast<ChatBlock *>(m_layout->itemAt(i)->widget())) out << b;
    }
    return out;
}

int ChatPane::blockCount() const { return blocks().size(); }
bool ChatPane::hasConversation() const { return blockCount() > 0; }

void ChatPane::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    updateCompactEmpty();
    hideSelectionBubble();
}

void ChatPane::updateCompactEmpty() {
    if (!m_emptyPageLayout || !m_emptyLayout) return;
    auto &t = theme();
    // At minimum window sizes (~480 px tall) the full welcome art would push
    // the action cards off the bottom of the scroll viewport, cutting their
    // labels mid-line; use a compact header instead.
    const bool compact = height() > 0 && height() < t.px(380);
    // When the conversation pane itself gets very narrow (e.g. the sidebar and
    // the Files panel both open at 720×480), lay the action cards out in one
    // column so their labels wrap/elide instead of being hard-clipped at the
    // pane edge.
    const bool narrow = width() > 0 && width() < t.px(420);
    if (compact == m_emptyCompact && narrow == m_emptyNarrow) return;
    m_emptyCompact = compact;
    m_emptyNarrow = narrow;
    applyEmptyLayout();
}

void ChatPane::applyEmptyLayout() {
    if (!m_emptyPageLayout || !m_emptyLayout) return;
    auto &t = theme();
    const bool compact = m_emptyCompact;
    const bool narrow = m_emptyNarrow;
    m_emptyPageLayout->setContentsMargins(t.px(narrow ? 8 : 24), t.px(compact ? 8 : 24),
                                          t.px(narrow ? 8 : 24), t.px(compact ? 8 : 24));
    m_emptyLayout->setSpacing(t.px(compact ? 4 : 10));
    m_emptyPageLayout->setStretch(0, compact ? 0 : 3);
    m_emptyPageLayout->setStretch(m_emptyPageLayout->count() - 1, compact ? 1 : 4);
    if (m_emptySpacer1) m_emptySpacer1->changeSize(0, t.px(compact ? 0 : 4), QSizePolicy::Minimum, QSizePolicy::Fixed);
    if (m_emptySpacer2) m_emptySpacer2->changeSize(0, t.px(compact ? 2 : 14), QSizePolicy::Minimum, QSizePolicy::Fixed);
    if (m_emptyGrid) {
        m_emptyGrid->setHorizontalSpacing(t.px(narrow ? 6 : 10));
        m_emptyGrid->setVerticalSpacing(t.px(compact ? 4 : 10));
        const int cols = narrow ? 1 : (m_quickActions.size() > 2 ? 2 : qMax(1, m_quickActions.size()));
        while (QLayoutItem *item = m_emptyGrid->takeAt(0)) delete item;
        for (int i = 0; i < m_emptyActionButtons.size(); ++i) {
            QWidget *b = m_emptyActionButtons.at(i);
            b->setMinimumWidth(t.px(narrow ? 84 : 140));
            m_emptyGrid->addWidget(b, i / qMax(1, cols), i % qMax(1, cols));
        }
    }
    if (m_emptyLogo) m_emptyLogo->setVisible(!m_emptySpinnerWanted && !compact);
    if (m_emptySubtitle) m_emptySubtitle->setVisible(m_emptySubtitleWanted && !compact);
    m_emptyPageLayout->invalidate();
}

void ChatPane::updateEmptyVisibility() {
    m_stack->setCurrentIndex(hasConversation() ? 1 : 0);
}

void ChatPane::updateComposerHeight() {
    auto &t = theme();
    const QFontMetrics fm(m_input->font());
    const int lines = qBound(1, qCeil(m_input->document()->size().height()), 8);
    const int h = lines * fm.lineSpacing() + t.px(4);
    if (m_input->height() != h) m_input->setFixedHeight(qMax(h, fm.lineSpacing() + t.px(4)));
}

void ChatPane::updateSendButton() {
    auto &t = theme();
    const auto &tk = t.tokens();
    if (m_busy) {
        m_sendBtn->setProperty("mode", "stop");
        m_sendBtn->setIcon(t.icon("square", tk.window));
        m_sendBtn->setEnabled(true);
        ui::describe(m_sendBtn, tr("Stop"), ui::withShortcut(tr("Stop the current turn"), QKeySequence(Qt::Key_Escape)));
    } else {
        m_sendBtn->setProperty("mode", "send");
        const bool canSend = m_composerEnabled
            && (!m_input->toPlainText().trimmed().isEmpty() || hasQuote());
        // A disabled QIcon mode would wash white-on-grey out; tint explicitly.
        m_sendBtn->setIcon(t.icon("arrow-up", canSend ? tk.accentText : tk.textFaint));
        m_sendBtn->setEnabled(canSend);
        ui::describe(m_sendBtn, tr("Send"), ui::withShortcut(tr("Send message"), QKeySequence(Qt::Key_Return)));
    }
    repolish(m_sendBtn);
}

QString ChatPane::outgoingPrompt(const QString &typed) const {
    if (!hasQuote()) return typed;
    QString out = QStringLiteral("> %1").arg(m_quotedAttribution.isEmpty() ? QStringLiteral("Quoted") : m_quotedAttribution);
    if (!out.endsWith(QLatin1Char(':'))) out += QLatin1Char(':');
    const QStringList lines = m_quotedText.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        out += QLatin1Char('\n');
        out += line.isEmpty() ? QStringLiteral(">") : (QStringLiteral("> ") + line);
    }
    if (!typed.isEmpty()) out += QStringLiteral("\n\n") + typed;
    return out;
}

void ChatPane::submit() {
    const QString typed = m_input->toPlainText().trimmed();
    if ((typed.isEmpty() && !hasQuote()) || m_busy || !m_composerEnabled) return;
    const QString text = outgoingPrompt(typed);
    m_lastSubmittedTyped = typed;
    m_lastSubmittedPrompt = text;
    if (m_history.isEmpty() || m_history.last() != text) m_history << text;
    m_historyPos = -1;
    emit promptSubmitted(text);
    // The owner decides whether it was accepted; clear only if it was taken
    // (a rejected prompt stays in the composer so nothing is lost).
}

void ChatPane::setQuote(const QString &text, const QString &attribution) {
    QString clean = text;
    clean.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    clean.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    clean.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    clean.replace(QChar::LineSeparator, QLatin1Char('\n'));
    clean = clean.trimmed();
    if (clean.isEmpty()) return;
    const QString attr = attribution.isEmpty() ? tr("Quoted text") : attribution;
    if (m_quotedText == clean && m_quotedAttribution == attr) {
        updateQuoteUi();
        return;
    }
    m_quotedText = clean;
    m_quotedAttribution = attr;
    updateQuoteUi();
    emit quoteChanged();
}

void ChatPane::clearQuote() {
    if (m_quotedText.isEmpty() && m_quotedAttribution.isEmpty()) {
        updateQuoteUi();
        return;
    }
    m_quotedText.clear();
    m_quotedAttribution.clear();
    updateQuoteUi();
    emit quoteChanged();
}

void ChatPane::updateQuoteUi() {
    auto &t = theme();
    const bool has = hasQuote();
    m_quoteBar->setVisible(has);
    if (has) {
        m_quoteAttribution->setText(m_quotedAttribution);
        QString preview = m_quotedText;
        preview.replace(QLatin1Char('\n'), QLatin1Char(' '));
        while (preview.contains(QStringLiteral("  "))) preview.replace(QStringLiteral("  "), QStringLiteral(" "));
        m_quotePreview->setFullText(preview);
        m_quoteBar->setAccessibleDescription(m_quotedAttribution + QStringLiteral(": ") + m_quotedText);
        m_quoteBar->setToolTip(m_quotedAttribution + QStringLiteral("\n") + m_quotedText);
        m_quoteIcon->setPixmap(t.pixmap(QStringLiteral("message-square-plus"), t.px(15), t.tokens().accent));
    }
    updateSendButton();
    if (m_composerCard && m_composerCard->layout()) m_composerCard->layout()->activate();
    updatePlaceholder();
}

void ChatPane::showSelectionBubble(const QString &text, const QRect &rectInPane,
                                   const QString &attribution, ChatBlock *block) {
    if (text.trimmed().isEmpty()) {
        hideSelectionBubble();
        return;
    }
    auto &t = theme();
    m_selText = text;
    m_selAttribution = attribution;
    m_selBlock = block;
    m_selRect = rectInPane;
    if (m_selQuoteBtn)
        ui::describe(m_selQuoteBtn, tr("Add to chat"),
                     attribution.isEmpty() ? tr("Quote the selected text in your message")
                                           : tr("Quote this selection (%1) in your message").arg(attribution));
    m_selBubble->ensurePolished();
    m_selBubble->resize(m_selBubble->sizeHint());
    const int w = m_selBubble->width();
    const int h = m_selBubble->height();
    const int gap = t.px(8);
    const int margin = t.px(6);
    const QRect r = rectInPane;
    int x = r.center().x() - w / 2;
    int y = 0;
    const int below = r.bottom() + gap;
    const int above = r.top() - gap - h;
    if (below + h <= height() - margin) {
        y = below;
    } else if (above >= margin) {
        y = above;
    } else {
        // Very small pane or a very tall selection: place beside the selection.
        if (r.right() + gap + w <= width() - margin) x = r.right() + gap;
        else if (r.left() - gap - w >= margin) x = r.left() - gap - w;
        y = qBound(margin, r.top(), qMax(margin, height() - h - margin));
    }
    x = qBound(margin, x, qMax(margin, width() - w - margin));
    y = qBound(margin, y, qMax(margin, height() - h - margin));
    QRect br(x, y, w, h);
    // Never cover the selected text itself when there is room to slide off it.
    if (br.intersects(r)) {
        const int tryBelow = r.bottom() + gap;
        const int tryAbove = r.top() - gap - h;
        if (tryBelow + h <= height() - margin) y = tryBelow;
        else if (tryAbove >= margin) y = tryAbove;
        else if (r.right() + gap + w <= width() - margin) { x = r.right() + gap; y = br.y(); }
        else if (r.left() - gap - w >= margin) { x = r.left() - gap - w; y = br.y(); }
        br = QRect(x, y, w, h);
    }
    m_selBubble->move(br.topLeft());
    m_selBubble->raise();
    m_selBubble->show();
}

void ChatPane::hideSelectionBubble() {
    if (m_selBubble && m_selBubble->isVisible()) m_selBubble->hide();
    m_selText.clear();
    m_selAttribution.clear();
    m_selRect = QRect();
    m_selBlock = nullptr;
}

void ChatPane::addSelectionToChat() {
    if (m_selText.trimmed().isEmpty()) {
        hideSelectionBubble();
        return;
    }
    const QString text = m_selText;
    const QString attr = m_selAttribution;
    hideSelectionBubble();
    setQuote(text, attr);
    if (m_input) {
        m_input->setFocus();
        QTextCursor c = m_input->textCursor();
        c.movePosition(QTextCursor::End);
        m_input->setTextCursor(c);
    }
}

void ChatPane::copySelection() {
    if (m_selText.isEmpty()) return;
    QApplication::clipboard()->setText(m_selText);
    // Keep focus and the visible selection on the source widget.
    QPointer<ChatBlock> block = m_selBlock;
    QWidget *body = block ? block->m_body : nullptr;
    if (auto *te = qobject_cast<QTextEdit *>(body)) {
        const QTextCursor c = te->textCursor();
        const int anchor = c.anchor();
        const int pos = c.position();
        te->setFocus();
        QTextCursor restored(te->document());
        restored.setPosition(anchor);
        restored.setPosition(pos, QTextCursor::KeepAnchor);
        te->setTextCursor(restored);
    }
}

bool ChatPane::isSelectionBubbleVisible() const {
    return m_selBubble && m_selBubble->isVisible();
}

void ChatPane::showLinkCopiedToast() {
    if (!m_linkToast) return;
    auto &t = theme();
    m_linkToast->setText(tr("Link copied"));
    m_linkToast->setAccessibleName(tr("Link copied"));
    m_linkToast->setToolTip(tr("The link address is on the clipboard"));
    m_linkToast->adjustSize();
    m_linkToast->resize(m_linkToast->sizeHint());
    const int x = qMax(t.px(6), (width() - m_linkToast->width()) / 2);
    const int y = qMax(t.px(6), height() - m_linkToast->height() - t.px(96));
    m_linkToast->move(x, y);
    m_linkToast->raise();
    m_linkToast->show();
    if (m_linkToastTimer) m_linkToastTimer->start();
}

void ChatPane::quoteLink(const QString &url) {
    setQuote(url, tr("Link"));
    if (m_input) {
        m_input->setFocus();
        QTextCursor c = m_input->textCursor();
        c.movePosition(QTextCursor::End);
        m_input->setTextCursor(c);
    }
}

QMenu *ChatPane::composerContextMenu(const QPoint &viewportPos, QWidget *parent) {
    auto *menu = new QMenu(parent);
    if (!m_input) return menu;
    const QTextCursor cur = m_input->cursorForPosition(viewportPos);
    const QTextBlock block = cur.block();
    const SpellChecker::WordRef ref = SpellChecker::wordAt(block.text(), cur.positionInBlock());
    const bool spellOn = m_spellChecker && m_spellChecker->isEnabled();
    const bool misspelled = spellOn && !ref.word.isEmpty() && m_spellChecker->isMisspelled(ref.word);

    if (misspelled) {
        const QStringList suggestions = m_spellChecker->suggestions(ref.word, 5);
        for (int i = 0; i < suggestions.size(); ++i) {
            const QString s = suggestions.at(i);
            QAction *a = menu->addAction(s);
            a->setData(QStringLiteral("suggestion"));
            a->setToolTip(tr("Replace with \"%1\"").arg(s));
            if (i == 0) {
                QFont f = a->font();
                f.setBold(true);
                a->setFont(f);
            }
            connect(a, &QAction::triggered, this, [this, blockPos = block.position(), ref, s]() {
                if (!m_input) return;
                QTextCursor c(m_input->document());
                c.setPosition(blockPos + ref.start);
                c.setPosition(blockPos + ref.start + ref.length, QTextCursor::KeepAnchor);
                c.insertText(s);
                m_input->setTextCursor(c);
                if (m_spellHighlighter) m_spellHighlighter->refresh();
            });
        }
        if (!suggestions.isEmpty()) menu->addSeparator();
        QAction *ignore = menu->addAction(tr("Ignore \"%1\"").arg(ref.word));
        ignore->setData(QStringLiteral("ignore"));
        ignore->setToolTip(tr("Ignore this word for the current session"));
        connect(ignore, &QAction::triggered, this, [this, w = ref.word]() {
            if (m_spellChecker) m_spellChecker->ignoreWord(w);
            if (m_spellHighlighter) m_spellHighlighter->refresh();
        });
        QAction *add = menu->addAction(tr("Add \"%1\" to Dictionary").arg(ref.word));
        add->setData(QStringLiteral("add"));
        add->setToolTip(tr("Remember this word in your personal dictionary"));
        connect(add, &QAction::triggered, this, [this, w = ref.word]() {
            if (m_spellChecker) m_spellChecker->addWord(w);
            if (m_spellHighlighter) m_spellHighlighter->refresh();
        });
        menu->addSeparator();
    }

    QAction *undo = menu->addAction(tr("Undo"));
    undo->setEnabled(m_input->document()->isUndoAvailable());
    connect(undo, &QAction::triggered, m_input, &QPlainTextEdit::undo);
    QAction *redo = menu->addAction(tr("Redo"));
    redo->setEnabled(m_input->document()->isRedoAvailable());
    connect(redo, &QAction::triggered, m_input, &QPlainTextEdit::redo);
    menu->addSeparator();
    const bool hasSel = m_input->textCursor().hasSelection();
    QAction *cut = menu->addAction(tr("Cut"));
    cut->setEnabled(hasSel && !m_input->isReadOnly());
    connect(cut, &QAction::triggered, m_input, &QPlainTextEdit::cut);
    QAction *copy = menu->addAction(tr("Copy"));
    copy->setEnabled(hasSel);
    connect(copy, &QAction::triggered, m_input, &QPlainTextEdit::copy);
    QAction *paste = menu->addAction(tr("Paste"));
    paste->setEnabled(m_input->canPaste() && !m_input->isReadOnly());
    connect(paste, &QAction::triggered, m_input, &QPlainTextEdit::paste);
    QAction *selectAll = menu->addAction(tr("Select All"));
    connect(selectAll, &QAction::triggered, m_input, &QPlainTextEdit::selectAll);
    menu->addSeparator();

    QAction *toggle = menu->addAction(tr("Check Spelling"));
    toggle->setCheckable(true);
    toggle->setChecked(spellOn);
    toggle->setData(QStringLiteral("toggle"));
    toggle->setToolTip(tr("Underline misspelled words while typing"));
    connect(toggle, &QAction::toggled, this, [this, toggle](bool on) {
        if (m_spellChecker && !m_spellChecker->setEnabled(on)) {
            const QSignalBlocker block(toggle);
            toggle->setChecked(!on);
            return;
        }
        if (m_spellHighlighter) {
            m_spellHighlighter->setEnabled(on);
            m_spellHighlighter->refresh();
        }
    });
    return menu;
}

QRect ChatPane::selectionBubbleBounds() const {
    return m_selBubble && m_selBubble->isVisible() ? m_selBubble->geometry() : QRect();
}

bool ChatPane::eventFilter(QObject *obj, QEvent *event) {
    // App-wide hooks for the floating selection bubble: click-away and Esc.
    if (m_selBubble && m_selBubble->isVisible()) {
        if (event->type() == QEvent::MouseButtonPress) {
            QWidget *target = qobject_cast<QWidget *>(obj);
            if (!target) {
                if (auto *me = static_cast<QMouseEvent *>(event))
                    target = QApplication::widgetAt(me->globalPos());
            }
            bool inside = false;
            for (QWidget *p = target; p; p = p->parentWidget()) {
                if (p == m_selBubble) { inside = true; break; }
            }
            if (!inside) hideSelectionBubble();
        } else if (event->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Escape) {
                hideSelectionBubble();
                return true;
            }
        }
    }
    if (m_input && obj == m_input->viewport() && event->type() == QEvent::Resize) updatePlaceholder();
    if (m_input && event->type() == QEvent::ContextMenu
        && (obj == m_input || obj == m_input->viewport())) {
        auto *ce = static_cast<QContextMenuEvent *>(event);
        QPoint vp = ce->pos();
        if (obj == m_input) vp = m_input->viewport()->mapFrom(m_input, vp);
        QMenu *menu = composerContextMenu(vp, this);
        if (menu) {
            menu->exec(ce->globalPos());
            delete menu;
        }
        return true;
    }
    if (obj == m_input && event->type() == QEvent::FocusIn) {
        m_composerCard->setProperty("focused", "true");
        repolish(m_composerCard);
    } else if (obj == m_input && event->type() == QEvent::FocusOut) {
        m_composerCard->setProperty("focused", "false");
        repolish(m_composerCard);
    }
    if (obj == m_input && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        const bool shift = key->modifiers() & Qt::ShiftModifier;
        if (m_commandMenuActive) {
            // The slash suggestion menu is open but the composer owns the
            // keyboard: arrows move the highlight, Enter picks it, Esc closes
            // the menu and keeps the typed text exactly as it is.
            switch (key->key()) {
                case Qt::Key_Escape:
                    emit commandMenuDismissed();
                    return true;
                case Qt::Key_Up:
                    emit commandMenuNavigate(-1);
                    return true;
                case Qt::Key_Down:
                    emit commandMenuNavigate(1);
                    return true;
                case Qt::Key_PageUp:
                    emit commandMenuNavigate(-8);
                    return true;
                case Qt::Key_PageDown:
                    emit commandMenuNavigate(8);
                    return true;
                case Qt::Key_Return:
                case Qt::Key_Enter:
                    if (!shift && !(key->modifiers() & Qt::AltModifier)) {
                        emit commandMenuTrigger();
                        return true;
                    }
                    break;
                default:
                    break;
            }
        }
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && !shift
            && !(key->modifiers() & Qt::AltModifier)) {
            submit();
            return true;
        }
        if (key->key() == Qt::Key_Escape && m_busy) {
            emit stopRequested();
            return true;
        }
        if (key->key() == Qt::Key_Escape && hasQuote()) {
            clearQuote();
            return true;
        }
        if (key->key() == Qt::Key_Up && !m_history.isEmpty()
            && (m_input->toPlainText().isEmpty() || m_historyPos >= 0)
            && m_input->textCursor().blockNumber() == 0) {
            m_historyPos = m_historyPos < 0 ? m_history.size() - 1 : qMax(0, m_historyPos - 1);
            setComposerText(m_history.at(m_historyPos));
            return true;
        }
        if (key->key() == Qt::Key_Down && m_historyPos >= 0) {
            ++m_historyPos;
            if (m_historyPos >= m_history.size()) {
                m_historyPos = -1;
                m_input->clear();
            } else {
                setComposerText(m_history.at(m_historyPos));
            }
            return true;
        }
        if (key->key() == Qt::Key_Slash && !m_input->isReadOnly()) {
            // The slash suggestion menu opens only for a slash that starts the
            // composer (an empty box, or the caret at position 0), driven by
            // composerTextChanged. The "/" is always inserted as normal text so
            // the user can keep typing in the composer — a slash-led message
            // ("/home/rick/x", "/ hello") stays their own text unless they pick
            // a command. A slash inside prose or a path is plain text (#117).
            return false;
        }
    }
    return QWidget::eventFilter(obj, event);
}

void ChatPane::addBlock(ChatBlock *block) {
    if (block) block->setMediaBaseDir(m_mediaBaseDir);
    // Insert before the trailing stretch.
    m_layout->insertWidget(m_layout->count() - 1, block);
    updateEmptyVisibility();
    connect(block, &ChatBlock::textSelectionChanged, this,
            [this, block](const QString &text, const QRect &rectInBlock) {
        if (text.trimmed().isEmpty()) {
            if (m_selBlock == block) hideSelectionBubble();
            return;
        }
        QString attr;
        switch (block->kind()) {
            case ChatBlock::User: attr = tr("From you"); break;
            case ChatBlock::Agent: attr = tr("From assistant"); break;
            case ChatBlock::Thinking: attr = tr("From thinking"); break;
            case ChatBlock::Tool: attr = tr("From tool output"); break;
            case ChatBlock::Notice: attr = tr("From chat"); break;
        }
        const QRect paneRect(block->mapTo(this, rectInBlock.topLeft()), rectInBlock.size());
        showSelectionBubble(text, paneRect, attr, block);
    });
    connect(block, &ChatBlock::linkCopied, this, [this](const QString &) {
        showLinkCopiedToast();
    });
    connect(block, &ChatBlock::linkQuoted, this, [this](const QString &url) {
        quoteLink(url);
    });
}

ChatBlock *ChatPane::activeBlock(ChatBlock::Kind kind) {
    switch (kind) {
        case ChatBlock::Thinking:
            if (!m_activeThinking) {
                m_activeThinking = new ChatBlock(ChatBlock::Thinking, m_chatPx, m_thinkingPx, m_toolPx, m_column);
                addBlock(m_activeThinking);
            }
            return m_activeThinking;
        case ChatBlock::Agent:
            if (!m_activeAgent) {
                // The answer starts: reasoning so far is complete.
                if (m_activeThinking) {
                    m_activeThinking->finalize();
                    m_activeThinking = nullptr;
                }
                m_activeAgent = new ChatBlock(ChatBlock::Agent, m_chatPx, m_thinkingPx, m_toolPx, m_column);
                addBlock(m_activeAgent);
            }
            return m_activeAgent;
        default:
            return nullptr;
    }
}

void ChatPane::closeActiveBlocks() {
    if (m_activeThinking) { m_activeThinking->finalize(); m_activeThinking = nullptr; }
    if (m_activeAgent) { m_activeAgent->finalize(); m_activeAgent = nullptr; }
}

void ChatPane::insertPathAt(int column, const QString &path) {
    // Insert the chosen path at the exact cursor column recorded when the
    // explicit path button opened the picker, then return focus to the composer.
    const QString text = m_input->toPlainText();
    const int pos = qBound(0, column, text.length());
    m_input->setPlainText(text.left(pos) + path + text.mid(pos));
    QTextCursor c = m_input->textCursor();
    c.setPosition(pos + path.length());
    m_input->setTextCursor(c);
    m_input->setFocus();
}

void ChatPane::appendUserMessage(const QString &text) {
    // A new user message closes any open streaming blocks from the prior turn.
    closeActiveBlocks();
    // A new turn always resumes following the bottom (the user just sent a prompt).
    m_followingBottom = true;
    auto *block = new ChatBlock(ChatBlock::User, m_chatPx, m_thinkingPx, m_toolPx, m_column);
    block->appendText(text);
    addBlock(block);
    // The prompt was accepted: clear the composer (and the quote that rode
    // with it) only if this is the message we just submitted.
    const QString trimmed = text.trimmed();
    const bool sentFromHere = !m_lastSubmittedPrompt.isEmpty()
        && trimmed == m_lastSubmittedPrompt.trimmed();
    if (m_input->toPlainText().trimmed() == trimmed
        || (sentFromHere && m_input->toPlainText().trimmed() == m_lastSubmittedTyped.trimmed())) {
        m_input->clear();
    }
    if (sentFromHere) {
        if (hasQuote()) clearQuote();
        m_lastSubmittedTyped.clear();
        m_lastSubmittedPrompt.clear();
    }
    scrollToBottom();
}

void ChatPane::appendNotice(const QString &text, ChatBlock::Level level) {
    closeActiveBlocks();
    auto *block = new ChatBlock(ChatBlock::Notice, m_chatPx, m_thinkingPx, m_toolPx, m_column);
    block->appendText(text);
    block->setLevel(level);
    addBlock(block);
    scrollToBottom();
}

void ChatPane::appendAgentChunk(const QString &text) {
    auto *block = activeBlock(ChatBlock::Agent);
    block->appendText(text);
    scrollToBottom();
}

void ChatPane::appendAgentReply(const QString &text) {
    closeActiveBlocks();
    auto *block = new ChatBlock(ChatBlock::Agent, m_chatPx, m_thinkingPx, m_toolPx, m_column);
    block->setMediaBaseDir(m_mediaBaseDir);
    block->appendText(text);
    block->finalize();
    addBlock(block);
    m_followingBottom = true;
    scrollToBottom();
}

void ChatPane::setMediaBaseDir(const QString &dir) {
    if (m_mediaBaseDir == dir) return;
    m_mediaBaseDir = dir;
    for (ChatBlock *b : blocks()) b->setMediaBaseDir(dir);
}

void ChatPane::appendAgentImage(const QByteArray &data, const QString &mimeType) {
    if (m_replayActive) {
        appendRestoreReplayAgentImage(data, mimeType);
        return;
    }
    const QImage img = media::decodeImageBytes(data, 1600);
    if (img.isNull()) return;
    media::Item item;
    item.source = media::Item::Memory;
    item.image = img;
    item.mimeType = mimeType;
    item.kind = media::Kind::Image;
    ChatBlock *block = activeBlock(ChatBlock::Agent);
    if (!block) return;
    block->addMediaItem(item);
    scrollToBottom();
}

void ChatPane::appendToolImage(const QString &id, const QByteArray &data, const QString &mimeType) {
    if (m_replayActive) {
        appendRestoreReplayToolImage(id, data, mimeType);
        return;
    }
    auto it = m_toolBlocks.find(id);
    if (it == m_toolBlocks.end()) return;
    const QImage img = media::decodeImageBytes(data, 1600);
    if (img.isNull()) return;
    media::Item item;
    item.source = media::Item::Memory;
    item.image = img;
    item.mimeType = mimeType;
    item.kind = media::Kind::Image;
    it.value()->addMediaItem(item);
    scrollToBottom();
}

int ChatPane::undoExchanges(int count) {
    if (count < 1) return 0;
    int removed = 0;
    while (removed < count) {
        const QList<ChatBlock *> all = blocks();
        int lastUser = -1;
        for (int i = all.size() - 1; i >= 0; --i) {
            if (all.at(i)->kind() == ChatBlock::User) { lastUser = i; break; }
        }
        if (lastUser < 0) break;
        for (int i = all.size() - 1; i >= lastUser; --i) {
            ChatBlock *b = all.at(i);
            m_layout->removeWidget(b);
            if (m_activeAgent == b) m_activeAgent = nullptr;
            if (m_activeThinking == b) m_activeThinking = nullptr;
            if (b->kind() == ChatBlock::Tool) m_toolBlocks.remove(b->toolId());
            b->deleteLater();
        }
        ++removed;
    }
    updateEmptyVisibility();
    if (removed > 0) scrollToBottom();
    return removed;
}

void ChatPane::appendThoughtChunk(const QString &text) {
    auto *block = activeBlock(ChatBlock::Thinking);
    block->appendText(text);
    scrollToBottom();
}

void ChatPane::addToolCall(const QString &id, const QString &title, const QString &kind) {
    // A tool call closes the current thinking/agent blocks so ordering is preserved.
    closeActiveBlocks();
    auto *block = new ChatBlock(ChatBlock::Tool, m_chatPx, m_thinkingPx, m_toolPx, m_column);
    block->m_toolId = id;
    block->setToolInfo(title, kind);
    block->setToolStatus(QStringLiteral("in_progress"), QString());
    addBlock(block);
    m_toolBlocks.insert(id, block);
    scrollToBottom();
}

void ChatPane::updateToolCall(const QString &id, const QString &status, const QString &output) {
    auto it = m_toolBlocks.find(id);
    if (it == m_toolBlocks.end()) return;
    it.value()->setToolStatus(status, output);
    scrollToBottom();
}

void ChatPane::finalizeTurn() {
    closeActiveBlocks();
    // Tools still "running" when the turn ends didn't report back.
    for (ChatBlock *b : qAsConst(m_toolBlocks)) {
        if (b->toolStatus() == "in_progress" || b->toolStatus() == "pending") {
            b->setToolStatus(QStringLiteral("completed"), QString());
        }
    }
    m_toolBlocks.clear();
    scrollToBottom();
}

void ChatPane::setBusy(bool busy, const QString &label) {
    m_busy = busy;
    m_busyText = label.isEmpty() ? tr("Hermes is working") : label;
    m_spinner->setVisible(busy);
    m_spinner->setRunning(busy);
    m_busyLabel->setVisible(busy);
    m_hint->setVisible(!busy);
    if (busy) {
        m_busyClock.start();
        m_busyLabel->setText(tr("%1 · 0:00 · Esc to stop").arg(m_busyText));
        m_busyTimer->start();
    } else {
        m_busyTimer->stop();
    }
    updateSendButton();
}

void ChatPane::clearConversation() {
    for (ChatBlock *b : blocks()) {
        m_layout->removeWidget(b);
        b->deleteLater();
    }
    m_activeThinking = nullptr;
    m_activeAgent = nullptr;
    m_toolBlocks.clear();
    updateEmptyVisibility();
}

void ChatPane::beginRestoreReplay() {
    m_replayActive = true;
    m_replayAgent.clear();
    m_replayThought.clear();
    m_replayAgentImages.clear();
    m_replayMessages.clear();
}

void ChatPane::flushReplayAgent() {
    if (m_replayAgent.isEmpty() && m_replayAgentImages.isEmpty()) return;
    ReplayMessage m;
    m.kind = ReplayMessage::Agent;
    m.text = m_replayAgent;
    m.images = m_replayAgentImages;
    m_replayMessages.append(m);
    m_replayAgent.clear();
    m_replayAgentImages.clear();
}

void ChatPane::flushReplayThought() {
    if (m_replayThought.isEmpty()) return;
    ReplayMessage m;
    m.kind = ReplayMessage::Thinking;
    m.text = m_replayThought;
    m_replayMessages.append(m);
    m_replayThought.clear();
}

void ChatPane::appendRestoreReplayAgentChunk(const QString &text) {
    if (!m_replayActive) return;
    // An answer following reasoning starts a new block, not a continuation of
    // the thought.
    flushReplayThought();
    m_replayAgent += text;
}

void ChatPane::appendRestoreReplayThoughtChunk(const QString &text) {
    if (!m_replayActive) return;
    // Reasoning after an answer is a separate collapsed block.
    flushReplayAgent();
    m_replayThought += text;
}

void ChatPane::appendRestoreReplayToolCallStarted(const QString &id, const QString &title,
                                                  const QString &kind) {
    if (!m_replayActive) return;
    flushReplayAgent();
    flushReplayThought();
    ReplayMessage m;
    m.kind = ReplayMessage::Tool;
    m.text = title;
    m.toolId = id;
    m.toolKind = kind;
    m.toolStatus = QStringLiteral("in_progress");
    m_replayMessages.append(m);
}

void ChatPane::appendRestoreReplayToolCallUpdated(const QString &id, const QString &status,
                                                  const QString &output) {
    if (!m_replayActive) return;
    for (int i = m_replayMessages.size() - 1; i >= 0; --i) {
        ReplayMessage &m = m_replayMessages[i];
        if (m.kind != ReplayMessage::Tool || m.toolId != id) continue;
        if (!status.isEmpty()) m.toolStatus = status;
        if (!output.isEmpty()) m.toolOutput = output;
        return;
    }
    // A resume that replays only the result update still deserves a card.
    flushReplayAgent();
    flushReplayThought();
    ReplayMessage m;
    m.kind = ReplayMessage::Tool;
    m.toolId = id;
    m.toolStatus = status.isEmpty() ? QStringLiteral("completed") : status;
    m.toolOutput = output;
    m_replayMessages.append(m);
}

void ChatPane::appendRestoreReplayUserChunk(const QString &text) {
    if (!m_replayActive) return;
    flushReplayAgent();
    flushReplayThought();
    if (!m_replayMessages.isEmpty() && m_replayMessages.last().kind == ReplayMessage::User)
        m_replayMessages.last().text += text;
    else {
        ReplayMessage m;
        m.kind = ReplayMessage::User;
        m.text = text;
        m_replayMessages.append(m);
    }
}

void ChatPane::appendRestoreReplayAgentImage(const QByteArray &data, const QString &mimeType) {
    if (!m_replayActive) return;
    flushReplayThought();
    const QImage img = media::decodeImageBytes(data, 1600);
    if (img.isNull()) return;
    media::Item item;
    item.source = media::Item::Memory;
    item.image = img;
    item.mimeType = mimeType;
    item.kind = media::Kind::Image;
    m_replayAgentImages.append(item);
}

void ChatPane::appendRestoreReplayToolImage(const QString &id, const QByteArray &data, const QString &mimeType) {
    if (!m_replayActive) return;
    const QImage img = media::decodeImageBytes(data, 1600);
    if (img.isNull()) return;
    media::Item item;
    item.source = media::Item::Memory;
    item.image = img;
    item.mimeType = mimeType;
    item.kind = media::Kind::Image;
    for (int i = m_replayMessages.size() - 1; i >= 0; --i) {
        ReplayMessage &m = m_replayMessages[i];
        if (m.kind != ReplayMessage::Tool || m.toolId != id) continue;
        m.images.append(item);
        return;
    }
    flushReplayAgent();
    flushReplayThought();
    ReplayMessage m;
    m.kind = ReplayMessage::Tool;
    m.toolId = id;
    m.toolStatus = QStringLiteral("completed");
    m.images.append(item);
    m_replayMessages.append(m);
}

void ChatPane::cancelRestoreReplay() {
    m_replayActive = false;
    m_replayAgent.clear();
    m_replayThought.clear();
    m_replayAgentImages.clear();
    m_replayMessages.clear();
}

void ChatPane::finishRestoreReplay() {
    if (!m_replayActive) return;
    flushReplayAgent();
    flushReplayThought();
    m_replayActive = false;
    if (m_replayMessages.isEmpty()) return;

    bool hasUser = false;
    for (const ReplayMessage &m : qAsConst(m_replayMessages))
        if (m.kind == ReplayMessage::User) { hasUser = true; break; }

    if (hasUser) {
        // A full history replay is authoritative: rebuild the visible
        // transcript from it instead of appending a second copy.
        const bool followedBottom = m_followingBottom;
        const int scrollValue = m_scroll && m_scroll->verticalScrollBar()
            ? m_scroll->verticalScrollBar()->value() : 0;
        clearConversation();
        for (const ReplayMessage &m : qAsConst(m_replayMessages)) {
            if (m.kind == ReplayMessage::Tool) {
                auto *block = new ChatBlock(ChatBlock::Tool, m_chatPx, m_thinkingPx, m_toolPx, m_column);
                block->setMediaBaseDir(m_mediaBaseDir);
                block->m_toolId = m.toolId;
                block->setToolInfo(m.text, m.toolKind);
                // The turn is over: a tool that never reported back finished
                // with the turn instead of staying "Running" forever.
                QString status = m.toolStatus;
                if (status.isEmpty() || status == QLatin1String("in_progress")
                    || status == QLatin1String("pending"))
                    status = QStringLiteral("completed");
                block->setToolStatus(status, m.toolOutput);
                for (const media::Item &img : m.images) block->addMediaItem(img);
                addBlock(block);
                continue;
            }
            ChatBlock::Kind kind = ChatBlock::Agent;
            if (m.kind == ReplayMessage::User) kind = ChatBlock::User;
            else if (m.kind == ReplayMessage::Thinking) kind = ChatBlock::Thinking;
            auto *block = new ChatBlock(kind, m_chatPx, m_thinkingPx, m_toolPx, m_column);
            block->setMediaBaseDir(m_mediaBaseDir);
            block->appendText(m.text);
            if (kind != ChatBlock::User) block->finalize();
            for (const media::Item &img : m.images) block->addMediaItem(img);
            addBlock(block);
        }
        m_replayMessages.clear();
        m_followingBottom = followedBottom;
        if (followedBottom) scrollToBottom();
        else if (m_scroll && m_scroll->verticalScrollBar()) {
            QTimer::singleShot(0, this, [this, scrollValue]() {
                if (!m_scroll || !m_scroll->verticalScrollBar()) return;
                m_scroll->verticalScrollBar()->setValue(
                    qMin(scrollValue, m_scroll->verticalScrollBar()->maximum()));
            });
        }
        return;
    }

    // An assistant-only replay (Hermes session/resume often replays just the
    // last answer): drop messages already present in the transcript, keep any
    // genuinely new ones, and never append a second copy of an existing reply.
    QHash<QString, int> existing;
    for (ChatBlock *b : blocks())
        if (b->kind() == ChatBlock::Agent) existing[b->plainText()]++;
    for (const ReplayMessage &m : qAsConst(m_replayMessages)) {
        if (m.kind != ReplayMessage::Agent) continue;
        auto it = existing.find(m.text);
        if (it != existing.end() && it.value() > 0) {
            --it.value();
            continue;
        }
        appendAgentReply(m.text);
        if (!m.images.isEmpty()) {
            const QList<ChatBlock *> all = blocks();
            if (!all.isEmpty())
                for (const media::Item &img : m.images) all.last()->addMediaItem(img);
        }
    }
    m_replayMessages.clear();
}

void ChatPane::applyFontSizes(int chatPx, int thinkingPx, int toolPx) {
    m_chatPx = chatPx;
    m_thinkingPx = thinkingPx;
    m_toolPx = toolPx;
    QFont f = m_input->font();
    f.setPixelSize(qMax(8, qRound(chatPx * theme().scale())));
    m_input->setFont(f);
    m_inputPlaceholder->setFont(f);
    updatePlaceholder();
    updateComposerHeight();
    // Restyle every existing block so the change is visible immediately.
    for (ChatBlock *b : blocks()) b->applyFontSizes(chatPx, thinkingPx, toolPx);
}

void ChatPane::scrollToBottom() {
    // Sticky: only pin to the bottom while we're actually following. If the user
    // has scrolled up to read, don't yank them back down on every chunk. The
    // rangeChanged hook pins once layout has caught up with new content.
    if (!m_followingBottom) return;
    QTimer::singleShot(0, this, [this]() {
        if (!m_followingBottom) return;
        if (auto *vbar = m_scroll->verticalScrollBar()) vbar->setValue(vbar->maximum());
    });
}
