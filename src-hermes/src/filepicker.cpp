#include "filepicker.h"

#include "theme.h"

#include <QDir>
#include <QFrame>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QVBoxLayout>

FilePicker::FilePicker(QWidget *parent) : QWidget(parent) {
    setupUI();
    // Like the command palette: a child of the main window that must stay hidden
    // until open() is called, otherwise it parks at (0,0) as a stray rectangle.
    hide();
}

void FilePicker::setupUI() {
    auto *overlayLayout = new QVBoxLayout(this);
    overlayLayout->setContentsMargins(0, 0, 0, 0);

    m_overlay = new QWidget(this);
    m_overlay->setObjectName("overlayDim");
    m_overlay->setAttribute(Qt::WA_StyledBackground);
    overlayLayout->addWidget(m_overlay); // fill the window so the dim + panel show

    auto &t = Theme::instance();
    auto *panel = new QFrame(m_overlay);
    panel->setObjectName("paletteSheet");
    panel->setMinimumSize(t.px(600), t.px(420));
    panel->setAccessibleName(tr("Insert a path"));
    auto *panelLayout = new QVBoxLayout(panel);
    panelLayout->setContentsMargins(t.px(14), t.px(12), t.px(14), t.px(12));
    panelLayout->setSpacing(t.px(6));

    m_pathLabel = new QLabel(panel);
    m_pathLabel->setObjectName("filePickerPath");
    m_pathLabel->setProperty("role", "faint");
    m_pathLabel->setWordWrap(true);
    panelLayout->addWidget(m_pathLabel);

    m_filter = new QLineEdit(panel);
    m_filter->setObjectName("paletteSearch");
    m_filter->setAccessibleName(tr("Filter files"));
    m_filter->setPlaceholderText(tr("Filter…   Enter inserts · double-click opens a folder · Esc closes"));
    panelLayout->addWidget(m_filter);

    m_list = new QListWidget(panel);
    m_list->setObjectName("paletteList");
    m_list->setIconSize(QSize(t.px(16), t.px(16)));
    m_list->setAccessibleName(tr("Files and folders"));
    panelLayout->addWidget(m_list, 1);

    auto *centering = new QVBoxLayout(m_overlay);
    centering->setContentsMargins(0, t.px(90), 0, 0);
    centering->addStretch();
    auto *panelRow = new QHBoxLayout();
    panelRow->addStretch();
    panelRow->addWidget(panel, 0);
    panelRow->addStretch();
    centering->addLayout(panelRow);
    centering->addStretch();

    connect(m_filter, &QLineEdit::textChanged, this, &FilePicker::onFilterTextChanged);
    // Double-click a folder to BROWSE into it (drill down). Enter / single-click
    // insert the highlighted entry — files and directories alike (dirs get a
    // trailing "/"), matching the CLI's path completion.
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (!item || item->text() == "..") return;
        const QString path = item->data(Qt::UserRole).toString();
        if (!path.isEmpty() && QFileInfo(path).isDir()) navigateTo(path);
    });
    connect(m_filter, &QLineEdit::returnPressed, this, &FilePicker::onRunHighlighted);

    // Esc handling: key events are delivered to whichever child has focus
    // (the filter box or the list), never to the overlay widget itself — so
    // install the filter on those children, not on `this`. The dimmed overlay
    // is filtered too: a click on it (outside the panel) dismisses the picker.
    m_filter->installEventFilter(this);
    m_list->installEventFilter(this);
    m_overlay->installEventFilter(this);
}

void FilePicker::open(const QString &root) {
    m_root = root;
    if (!m_unavailableMessage.isEmpty()) {
        m_list->clear();
        m_pathLabel->setText(m_remoteRoot.isEmpty()
                                 ? m_unavailableMessage
                                 : QStringLiteral("%1\n%2").arg(m_remoteRoot, m_unavailableMessage));
        if (parentWidget()) setGeometry(parentWidget()->rect());
        show();
        raise();
        m_filter->setFocus();
        return;
    }
    navigateTo(root);
    if (parentWidget()) setGeometry(parentWidget()->rect());
    show();
    raise();
    m_filter->setFocus();
}

void FilePicker::closeOverlay() {
    hide();
    // Hand keyboard focus back to the composer so the user can keep typing
    // right after closing the picker (Esc) or inserting a path.
    if (auto *input = parentWidget()->findChild<QWidget *>("composerInput"))
        input->setFocus();
}

void FilePicker::setRemoteMapping(const QString &remoteRoot, const QString &localMountRoot) {
    m_unavailableMessage.clear();
    m_remoteRoot = QDir::cleanPath(remoteRoot);
    if (m_remoteRoot.isEmpty() || m_remoteRoot == QLatin1String(".")) m_remoteRoot = QStringLiteral("/");
    m_localRoot = QDir::cleanPath(localMountRoot);
}

void FilePicker::clearRemoteMapping() {
    m_remoteRoot.clear();
    m_localRoot.clear();
    m_unavailableMessage.clear();
}

void FilePicker::showUnavailable(const QString &remoteRoot, const QString &message) {
    m_remoteRoot = QDir::cleanPath(remoteRoot);
    m_localRoot.clear();
    m_unavailableMessage = message;
    m_root.clear();
    m_current.clear();
    m_list->clear();
    m_pathLabel->setText(QStringLiteral("%1\n%2").arg(remoteRoot, message));
    if (parentWidget()) setGeometry(parentWidget()->rect());
    show();
    raise();
    m_filter->setFocus();
}

QString FilePicker::remoteForLocal(const QString &local) const {
    if (m_remoteRoot.isEmpty() || m_localRoot.isEmpty()) return local;
    const QString root = QDir::cleanPath(m_localRoot);
    const QString clean = QDir::cleanPath(local);
    if (clean == root) return m_remoteRoot;
    const QString prefix = root == QLatin1String("/") ? root : root + QLatin1Char('/');
    if (!clean.startsWith(prefix)) return local;
    const QString rel = clean.mid(prefix.size());
    if (m_remoteRoot == QLatin1String("/")) return QStringLiteral("/") + rel;
    return m_remoteRoot + QLatin1Char('/') + rel;
}

QString FilePicker::pathLabelText() const { return m_pathLabel ? m_pathLabel->text() : QString(); }

QString FilePicker::currentDisplayPath() const {
    if (!m_current.isEmpty()) return remoteForLocal(m_current);
    return m_root;
}

void FilePicker::navigateTo(const QString &dir) {
    if (!m_unavailableMessage.isEmpty()) return;
    QString clean = QDir::cleanPath(dir);
    // Never navigate above the root: the picker is a browser rooted at the
    // workspace (or the remote mount), not a way into local app data.
    if (!m_localRoot.isEmpty()) {
        const QString root = QDir::cleanPath(m_localRoot);
        if (clean != root && !clean.startsWith(root + QLatin1Char('/'))) clean = root;
    }
    m_current = clean;
    m_pathLabel->setText(m_root.isEmpty() ? clean : remoteForLocal(clean));
    refreshList();
}

void FilePicker::refreshList() {
    const QString filter = m_filter->text().trimmed().toLower();
    if (!m_unavailableMessage.isEmpty()) {
        m_list->clear();
        m_pathLabel->setText(m_unavailableMessage);
        return;
    }
    QDir dir(m_current);
    if (!dir.exists()) {
        m_list->clear();
        return;
    }
    // Directories first, then files, each alphabetical. Hidden entries are
    // skipped to match the Hermes CLI's default file picker.
    const auto entries = dir.entryInfoList(
        QDir::Dirs | QDir::Files, QDir::Name);

    m_list->clear();
    // A ".." row at the top lets the user climb out of the cwd (e.g. to reach
    // /tmp when rooted at a workspace). Omitted at the clamped root (filesystem
    // root, or the sshfs mount root for a remote workspace).
    const QString clampedRoot = m_localRoot.isEmpty() ? QStringLiteral("/") : QDir::cleanPath(m_localRoot);
    const bool atClamp = QDir::cleanPath(m_current) == clampedRoot;
    if (!atClamp) {
        auto *up = new QListWidgetItem("..", m_list);
        QDir parent(m_current);
        parent.cdUp();
        up->setData(Qt::UserRole, parent.absolutePath());
        up->setToolTip(tr("Go to parent directory"));
        up->setIcon(Theme::instance().icon("arrow-up"));
    }
    for (const QFileInfo &info : entries) {
        if (info.isHidden()) continue;
        const QString name = info.fileName();
        if (!filter.isEmpty() && !name.toLower().contains(filter)) continue;
        const bool isDir = info.isDir();
        auto *item = new QListWidgetItem(
            QString("%1%2").arg(name, isDir ? "/" : ""), m_list);
        item->setData(Qt::UserRole, info.absoluteFilePath());
        // Directories get a subtle folder glyph so they read as navigable.
        item->setIcon(Theme::instance().icon(isDir ? "folder" : "file-text",
                                             isDir ? Theme::instance().tokens().accent : QColor()));
        item->setToolTip(remoteForLocal(info.absoluteFilePath()));
    }
    if (m_list->currentRow() < 0 && m_list->count() > 0) {
        m_list->setCurrentRow(0);
    }
}

void FilePicker::onFilterTextChanged(const QString &text) {
    Q_UNUSED(text);
    refreshList();
}

void FilePicker::selectItem(QListWidgetItem *item) {
    // The ".." row is a navigation control, not a real entry — Enter on it
    // climbs to the parent directory.
    if (item->text() == "..") {
        navigateTo(item->data(Qt::UserRole).toString());
        return;
    }
    const QString path = item->data(Qt::UserRole).toString();
    // Insert the entry: files as-is, directories with a trailing "/" so the
    // reference reads as a folder — matching the CLI's path completion, which
    // is how you reference a directory like /tmp in your message.
    const bool isDir = QFileInfo(path).isDir();
    const QString shown = remoteForLocal(path);
    const QString text = isDir ? shown + "/" : shown;
    emit pathSelected(text);
    closeOverlay();
}

void FilePicker::onRunHighlighted() {
    if (!m_unavailableMessage.isEmpty()) return;
    auto *item = m_list->currentItem();
    if (item) {
        selectItem(item);
        return;
    }
    // No highlighted entry: if the filter text names an existing subdirectory,
    // drill into it directly (fast navigation without clicking).
    const QString candidate = m_current + "/" + m_filter->text().trimmed();
    if (!m_filter->text().trimmed().isEmpty() && QFileInfo(candidate).isDir()) {
        navigateTo(candidate);
    }
}

bool FilePicker::eventFilter(QObject *obj, QEvent *event) {
    // Key events reach the focused child (filter box or list), not the overlay
    // widget itself — so catch Esc on any of them and close the picker.
    if ((obj == m_filter || obj == m_list) && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->key() == Qt::Key_Escape) {
            closeOverlay();
            return true;
        }
        // Up/down arrows move the highlighted entry (and scroll the list) while
        // the filter box has focus, like a dropdown — browse without clicking.
        // (When the list itself has focus, QListWidget handles arrows natively.)
        if (obj == m_filter && (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down)) {
            if (m_list->count() > 0) {
                int row = m_list->currentRow();
                if (row < 0) row = 0;
                int next = (key->key() == Qt::Key_Up) ? row - 1 : row + 1;
                if (next < 0) next = 0;
                if (next >= m_list->count()) next = m_list->count() - 1;
                m_list->setCurrentRow(next);
            }
            return true;
        }
    }
    if (obj == m_overlay && event->type() == QEvent::MouseButtonPress) {
        // A click outside the panel cancels, like Esc.
        closeOverlay();
        return true;
    }
    return QWidget::eventFilter(obj, event);
}
