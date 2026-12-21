#include "filepane.h"

#include "filescanner.h"
#include "hostmanager.h"
#include "remotemount.h"
#include "theme.h"
#include "uiutil.h"
#include "workspacepicker.h"

#include <QClipboard>
#include <QDesktopServices>
#include <QScopedPointer>
#include <QGuiApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QString humanSize(qint64 bytes) {
    if (bytes < 1024) return QObject::tr("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QObject::tr("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024) return QObject::tr("%1 MB").arg(bytes / (1024.0 * 1024), 0, 'f', 1);
    return QObject::tr("%1 GB").arg(bytes / (1024.0 * 1024 * 1024), 0, 'f', 1);
}

QString sectionOfKind(const QString &kind) {
    if (kind == QLatin1String("place") || kind == QLatin1String("fleet")) return QStringLiteral("Places");
    if (kind == QLatin1String("device")) return QStringLiteral("Devices");
    if (kind == QLatin1String("hermes") || kind == QLatin1String("ssh")) return QStringLiteral("Hosts");
    if (kind == QLatin1String("fstab") || kind == QLatin1String("mount")) return QStringLiteral("Mounts & Shares");
    if (kind == QLatin1String("bookmark")) return QStringLiteral("Bookmarks");
    if (kind == QLatin1String("connect")) return QStringLiteral("Mounts & Shares");
    return QString();
}

}  // namespace

FilePane::FilePane(QWidget *parent) : QWidget(parent) {
    auto &t = Theme::instance();
    setObjectName(QStringLiteral("filePane"));
    auto *rootLayout = new QHBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // ── Locations sidebar (Places / Devices / Hosts / Mounts & Shares /
    //    Bookmarks) — FileBoss-style, collapsible, present with Files. ──────
    m_sidebar = new QListWidget(this);
    m_sidebar->setObjectName(QStringLiteral("filePaneSidebar"));
    m_sidebar->setAccessibleName(tr("Locations"));
    m_sidebar->setToolTip(tr("Places, devices, Hermes/discovered hosts, mounts and bookmarks"));
    m_sidebar->setIconSize(QSize(t.px(16), t.px(16)));
    m_sidebar->setFrameShape(QFrame::NoFrame);
    m_sidebar->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_sidebar->setTextElideMode(Qt::ElideMiddle);
    m_sidebar->setContextMenuPolicy(Qt::CustomContextMenu);
    m_sidebar->setFixedWidth(t.px(212));
    m_sidebar->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_sidebar->setTextElideMode(Qt::ElideMiddle);
    rootLayout->addWidget(m_sidebar, 0);

    auto *content = new QWidget(this);
    auto *outer = new QVBoxLayout(content);
    outer->setContentsMargins(t.px(10), t.px(8), t.px(10), t.px(8));
    outer->setSpacing(t.px(6));
    rootLayout->addWidget(content, 1);

    // Path line: where you are, with sidebar toggle / Up / hidden / open.
    auto *bar = new QWidget(content);
    auto *bl = new QHBoxLayout(bar);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(t.px(4));
    m_sidebarToggle = new QPushButton(bar);
    m_sidebarToggle->setObjectName(QStringLiteral("filePaneSidebarToggle"));
    m_sidebarToggle->setIcon(t.icon(QStringLiteral("panel-left")));
    m_sidebarToggle->setProperty("role", "ghost");
    m_sidebarToggle->setCheckable(true);
    m_sidebarToggle->setChecked(true);
    m_sidebarToggle->setToolTip(tr("Show or hide locations"));
    ui::describe(m_sidebarToggle, tr("Locations sidebar"));
    m_up = new QPushButton(bar);
    m_up->setObjectName(QStringLiteral("filePaneUp"));
    m_up->setIcon(t.icon("arrow-up"));
    m_up->setProperty("role", "ghost");
    m_up->setToolTip(tr("Parent folder"));
    ui::describe(m_up, tr("Parent folder"));
    m_pathLabel = new ui::ElidedLabel(bar, Qt::ElideMiddle);
    m_pathLabel->setProperty("role", "faint");
    m_hidden = new QPushButton(bar);
    m_hidden->setIcon(t.icon("eye"));
    m_hidden->setProperty("role", "ghost");
    m_hidden->setCheckable(true);
    m_hidden->setToolTip(tr("Show hidden files"));
    ui::describe(m_hidden, tr("Hidden files"));
    m_open = new QPushButton(bar);
    m_open->setIcon(t.icon("folder-open"));
    m_open->setProperty("role", "ghost");
    m_open->setToolTip(tr("Open the selection in your file manager or editor"));
    ui::describe(m_open, tr("Open externally"));
    bl->addWidget(m_sidebarToggle);
    bl->addWidget(m_up);
    bl->addWidget(m_pathLabel, 1);
    bl->addWidget(m_hidden);
    bl->addWidget(m_open);
    outer->addWidget(bar);

    m_filter = new QLineEdit(content);
    m_filter->setPlaceholderText(tr("Filter…  (Enter opens a folder)"));
    m_filter->setClearButtonEnabled(true);
    ui::describe(m_filter, tr("Filter files"));
    outer->addWidget(m_filter);

    m_split = new QSplitter(Qt::Vertical, content);
    m_split->setChildrenCollapsible(false);

    m_list = new QListView(m_split);
    m_list->setObjectName(QStringLiteral("fileList"));
    m_list->setUniformItemSizes(true);
    m_list->setIconSize(QSize(t.px(16), t.px(16)));
    m_list->setAccessibleName(tr("Files"));
    m_list->setTextElideMode(Qt::ElideMiddle);
    m_split->addWidget(m_list);

    auto *preview = new QWidget(m_split);
    auto *pl = new QVBoxLayout(preview);
    pl->setContentsMargins(0, t.px(4), 0, 0);
    pl->setSpacing(t.px(4));
    m_previewTitle = new ui::ElidedLabel(preview, Qt::ElideMiddle);
    m_previewTitle->setObjectName(QStringLiteral("filePreviewTitle"));
    m_previewTitle->setProperty("role", "faint");
    m_previewImage = new QLabel(preview);
    m_previewImage->setAlignment(Qt::AlignCenter);
    m_previewImage->setMinimumHeight(t.px(120));
    m_previewImage->setScaledContents(false);
    m_previewText = new QPlainTextEdit(preview);
    m_previewText->setReadOnly(true);
    m_previewText->setObjectName(QStringLiteral("filePreview"));
    m_previewText->setPlaceholderText(tr("Select a file to look inside it."));
    QFont mono(QStringLiteral("monospace"));
    mono.setStyleHint(QFont::Monospace);
    mono.setPixelSize(t.px(12));
    m_previewText->setFont(mono);
    pl->addWidget(m_previewTitle);
    pl->addWidget(m_previewImage);
    pl->addWidget(m_previewText, 1);
    m_split->addWidget(preview);
    m_split->setStretchFactor(0, 3);
    m_split->setStretchFactor(1, 2);
    outer->addWidget(m_split, 1);

    m_scanner = new DirectoryScanner(this);
    m_model = new FileListModel(m_scanner, this);
    m_proxy = new QSortFilterProxyModel(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    m_proxy->setFilterKeyColumn(0);
    m_list->setModel(m_proxy);

    connect(m_scanner, &DirectoryScanner::changed, this, [this]() {
        const QString rootPath = m_scanner->root();
        if (!m_clampRoot.isEmpty()) m_pathLabel->setFullText(displayPathFor(rootPath));
        else m_pathLabel->setFullText(QDir::toNativeSeparators(rootPath));
        m_pathLabel->setToolTip(m_scanner->error().isEmpty() ? m_pathLabel->fullText() : m_scanner->error());
        if (m_selectedPath.isEmpty()) return;
        // A poll can remove the selected file (or the folder we were browsing).
        // Never keep a preview of something that is no longer there: clear it
        // promptly instead of waiting for the user to click elsewhere.
        if (!QFileInfo::exists(m_selectedPath) || !isListed(m_selectedPath)) {
            m_selectedPath.clear();
            const QSignalBlocker block(m_list->selectionModel());
            m_list->setCurrentIndex(QModelIndex());
            clearPreview();
            return;
        }
        // Still listed: refresh metadata/content, and re-select the same row
        // after the model reset if the view lost its current index.
        if (!m_list->currentIndex().isValid()) {
            for (int row = 0; row < m_proxy->rowCount(); ++row) {
                const QModelIndex idx = m_proxy->index(row, 0);
                if (idx.data(FileListModel::PathRole).toString() == m_selectedPath) {
                    QSignalBlocker block(m_list->selectionModel());
                    m_list->setCurrentIndex(idx);
                    break;
                }
            }
        }
        showPreview(m_selectedPath, QString());
    });
    connect(m_list, &QListView::activated, this, &FilePane::onActivated);
    connect(m_list->selectionModel(), &QItemSelectionModel::currentChanged, this,
            &FilePane::onSelectionChanged);
    connect(m_filter, &QLineEdit::textChanged, this, &FilePane::onFilterChanged);
    connect(m_filter, &QLineEdit::returnPressed, this, [this]() {
        const QModelIndex idx = m_list->currentIndex();
        if (idx.isValid() && idx.data(FileListModel::IsDirRole).toBool()) onActivated(idx);
    });
    connect(m_up, &QPushButton::clicked, this, &FilePane::goUp);
    connect(m_sidebarToggle, &QPushButton::clicked, this, &FilePane::toggleSidebar);
    connect(m_hidden, &QPushButton::toggled, this, [this](bool on) {
        m_scanner->setShowHidden(on);
        m_hidden->setIcon(Theme::instance().icon(on ? "eye" : "eye"));
    });
    connect(m_open, &QPushButton::clicked, this, [this]() {
        if (m_selectedPath.isEmpty()) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_selectedPath));
    });
    connect(m_sidebar, &QListWidget::itemClicked, this, &FilePane::onSidebarItemClicked);
    connect(m_sidebar, &QListWidget::customContextMenuRequested, this, &FilePane::onSidebarContextMenu);
    connect(&Theme::instance(), &Theme::changed, this, &FilePane::restyle);

    refreshLocations();
    updateSidebarVisibility();
}

FilePane::~FilePane() = default;

QWidget *FilePane::locationsSidebar() const { return m_sidebar; }

void FilePane::refreshLocations() {
    if (!m_sidebar) return;
    const auto &t = Theme::instance();
    const auto &tk = t.tokens();
    m_sidebar->clear();
    const QList<Location> locs = Locations::discover(HostManager::activeId());
    QString lastSection;
    auto addHeader = [&](const QString &text) {
        auto *header = new QListWidgetItem(text.toUpper(), m_sidebar);
        header->setFlags(Qt::NoItemFlags);
        QFont f = header->font();
        f.setBold(true);
        f.setPixelSize(t.px(10));
        header->setFont(f);
        header->setForeground(tk.textFaint);
        header->setSizeHint(QSize(10, t.px(24)));
        header->setData(Locations::KindRole, QStringLiteral("header"));
    };
    auto addPlaceholder = [&](const QString &text) {
        auto *it = new QListWidgetItem(text, m_sidebar);
        it->setFlags(Qt::NoItemFlags);
        it->setForeground(tk.textFaint);
        it->setSizeHint(QSize(10, t.px(24)));
        it->setData(Locations::KindRole, QStringLiteral("header"));
    };
    bool bookmarksShown = false;
    for (const Location &loc : locs) {
        const QString sec = sectionOfKind(loc.kind);
        if (!sec.isEmpty() && sec != lastSection) {
            // Keep the optional Connect-to-server action at the end of the
            // Mounts & Shares section, and bookmarks after it.
            if (sec == QLatin1String("Bookmarks")) {
                // Connect entry was last in the previous iteration's group.
            }
            addHeader(sec);
            lastSection = sec;
            if (sec == QLatin1String("Bookmarks")) bookmarksShown = true;
        }
        if (loc.kind == QLatin1String("bookmark")) bookmarksShown = true;
        const bool hostEntry = loc.kind == QLatin1String("hermes");
        QString label = loc.label;
        if (hostEntry) label = loc.badge;   // "box Hermes" / "Local Hermes" (fits the narrow sidebar)
        else if (loc.kind == QLatin1String("ssh")) label += QStringLiteral(" · ") + loc.badge;
        auto *item = new QListWidgetItem(label, m_sidebar);
        item->setData(Locations::KindRole, loc.kind);
        item->setData(Locations::PathRole, loc.path);
        item->setData(Locations::DestinationRole, loc.destination);
        item->setData(Locations::HostIdRole, loc.hostId);
        item->setData(Locations::BadgeRole, loc.badge);
        item->setData(Locations::RemoteRole, loc.remote);
        item->setData(Locations::MountedRole, loc.mounted);
        item->setData(Locations::ActiveRole, loc.active);
        item->setData(Locations::LocationIdRole, loc.id);
        item->setData(Locations::DetailRole, loc.detail);
        item->setData(Locations::OptionsRole, loc.options);
        item->setData(Locations::LocalPathRole, loc.localPath);
        item->setToolTip(loc.detail.isEmpty() ? label : loc.detail);
        item->setData(Qt::AccessibleTextRole,
                      tr("%1, %2").arg(loc.label, loc.badge.isEmpty() ? tr("location") : loc.badge));
        item->setSizeHint(QSize(10, t.px(30)));
        QString iconName = QStringLiteral("folder");
        if (loc.kind == QLatin1String("place")) iconName = loc.label == QLatin1String("Home") ? "house" : "folder";
        else if (loc.kind == QLatin1String("device")) iconName = "plug";
        else if (loc.kind == QLatin1String("hermes"))
            iconName = loc.local ? QStringLiteral("monitor") : QStringLiteral("network");
        else if (loc.kind == QLatin1String("ssh")) iconName = "network";
        else if (loc.kind == QLatin1String("fstab") || loc.kind == QLatin1String("mount")) iconName = "folder-open";
        else if (loc.kind == QLatin1String("bookmark")) iconName = "network";
        else if (loc.kind == QLatin1String("connect")) iconName = "plug";
        item->setIcon(t.icon(iconName, loc.active ? tk.accent : tk.textMuted));
        QFont f = item->font();
        if (loc.active) f.setBold(true);
        item->setFont(f);
        if ((loc.remote || loc.kind == QLatin1String("fstab")) && !loc.mounted
            && loc.kind != QLatin1String("connect")) {
            item->setForeground(tk.textMuted);
        }
        if (loc.kind == QLatin1String("connect") && m_sidebar->count() > 0) {
            // Marker for the bookmarks placeholder check below.
        }
    }
    if (!bookmarksShown) {
        addHeader(QStringLiteral("Bookmarks"));
        addPlaceholder(tr("No saved servers yet"));
    }
    if (!RemoteMount::sshfsAvailable()) {
        auto *warn = new QListWidgetItem(tr("sshfs not installed"), m_sidebar);
        warn->setFlags(Qt::NoItemFlags);
        warn->setForeground(tk.warning);
        warn->setToolTip(RemoteMount::sshfsMissingHint());
        warn->setData(Locations::KindRole, QStringLiteral("header"));
        warn->setData(Qt::AccessibleTextRole, RemoteMount::sshfsMissingHint());
        warn->setSizeHint(QSize(10, t.px(28)));
    }
}

void FilePane::onSidebarItemClicked(QListWidgetItem *item) {
    if (!item) return;
    const QString kind = item->data(Locations::KindRole).toString();
    if (kind.isEmpty() || kind == QLatin1String("header")) return;
    Location loc;
    loc.kind = kind;
    loc.id = item->data(Locations::LocationIdRole).toString();
    loc.label = item->text().section(QStringLiteral(" · "), 0, 0);
    loc.path = item->data(Locations::PathRole).toString();
    loc.localPath = item->data(Locations::LocalPathRole).toString();
    loc.destination = item->data(Locations::DestinationRole).toString();
    loc.badge = item->data(Locations::BadgeRole).toString();
    loc.options = item->data(Locations::OptionsRole).toString();
    loc.detail = item->data(Locations::DetailRole).toString();
    loc.remote = item->data(Locations::RemoteRole).toBool();
    loc.mounted = item->data(Locations::MountedRole).toBool();
    loc.active = item->data(Locations::ActiveRole).toBool();
    loc.local = !loc.remote;
    openLocation(loc);
}

void FilePane::openLocationById(const QString &locationId) {
    if (!m_sidebar) return;
    for (int i = 0; i < m_sidebar->count(); ++i) {
        auto *it = m_sidebar->item(i);
        if (it->data(Locations::LocationIdRole).toString() == locationId) {
            onSidebarItemClicked(it);
            return;
        }
    }
}

void FilePane::openLocation(const Location &loc) {
    const QString kind = loc.kind;
    if (kind == QLatin1String("connect")) {
        openConnectDialog();
        return;
    }
    if (kind == QLatin1String("place") || kind == QLatin1String("device")
        || kind == QLatin1String("fleet")) {
        if (!loc.path.isEmpty()) setRoot(loc.path);
        refreshLocations();
        return;
    }
    if (kind == QLatin1String("mount")) {
        if (!loc.localPath.isEmpty()) setRoot(loc.localPath);
        else if (!loc.path.isEmpty()) setRoot(loc.path);
        refreshLocations();
        return;
    }
    if (kind == QLatin1String("fstab")) {
        if (loc.remote && !loc.destination.isEmpty()) {
            openRemote(loc.destination, QProcess::splitCommand(loc.options), loc.path, loc.options);
        } else if (loc.mounted || !loc.remote) {
            if (loc.mounted && QDir(loc.localPath.isEmpty() ? loc.path : loc.localPath).exists())
                setRoot(loc.localPath.isEmpty() ? loc.path : loc.localPath);
            else
                showMessage(tr("%1 is not mounted. Mount it from your system (fstab entry) to browse it here.\n%2")
                                .arg(loc.path, loc.detail));
        }
        refreshLocations();
        return;
    }
    if (kind == QLatin1String("hermes") && loc.local) {
        setRoot(loc.path.isEmpty() ? QDir::homePath() : loc.path);
        refreshLocations();
        return;
    }
    // Remote host / SSH alias / bookmark: mount and browse over sshfs.
    QString dest = loc.destination.trimmed();
    QString remote = loc.path.trimmed();
    if (remote.isEmpty()) remote = QStringLiteral("/");
    if (loc.active && !m_workspaceHintDest.isEmpty() && !m_workspaceHintPath.isEmpty()
        && dest == m_workspaceHintDest) {
        remote = m_workspaceHintPath;
    }
    if (dest.isEmpty()) {
        showUnavailable(tr("Remote host"), tr("That host has no SSH destination."));
        return;
    }
    openRemote(dest, QProcess::splitCommand(loc.options), remote, loc.options);
    refreshLocations();
}

QMenu *FilePane::createSidebarContextMenu(QListWidgetItem *item) {
    if (!item) return nullptr;
    const QString kind = item->data(Locations::KindRole).toString();
    if (kind.isEmpty() || kind == QLatin1String("header")) return nullptr;
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("fileSidebarContextMenu"));
    const QString detail = item->data(Locations::DetailRole).toString();
    const QString dest = item->data(Locations::DestinationRole).toString();
    const QString path = item->data(Locations::PathRole).toString();
    const QString localPath = item->data(Locations::LocalPathRole).toString();
    const bool remoteKind = kind == QLatin1String("bookmark") || kind == QLatin1String("ssh")
                            || kind == QLatin1String("hermes");
    QString point;
    if (remoteKind)
        point = RemoteMount::mountPointFor(dest, path.isEmpty() ? QStringLiteral("/") : path);
    else
        point = localPath.isEmpty() ? path : localPath;
    if (kind == QLatin1String("fstab") || kind == QLatin1String("mount") || remoteKind) {
        // Mounted sshfs rows carry RemoteRole too (Locations::sshfsMounts), so
        // they get the same remote/mounted context actions as bookmarks/fstab.
        const bool remote = item->data(Locations::RemoteRole).toBool()
                            || kind == QLatin1String("bookmark") || kind == QLatin1String("ssh");
        if (remote) {
            if (kind == QLatin1String("mount")) {
                auto *open = menu->addAction(tr("Open"));
                open->setObjectName(QStringLiteral("sidebarOpenMount"));
                open->setToolTip(tr("Open %1").arg(point));
                connect(open, &QAction::triggered, this, [this, item]() { onSidebarItemClicked(item); });
            } else {
                auto *connectAction = menu->addAction(tr("Connect / Mount"));
                connectAction->setObjectName(QStringLiteral("sidebarConnectMount"));
                connectAction->setToolTip(tr("Mount %1").arg(point));
                connect(connectAction, &QAction::triggered, this, [this, item]() { onSidebarItemClicked(item); });
            }
            const bool mounted = !point.isEmpty() && RemoteMount::isMounted(point);
            auto *unmount = menu->addAction(tr("Unmount"));
            unmount->setObjectName(QStringLiteral("sidebarUnmount"));
            unmount->setToolTip(mounted ? tr("Unmount %1").arg(point)
                                        : tr("%1 is not mounted").arg(point));
            unmount->setEnabled(mounted);
            connect(unmount, &QAction::triggered, this, [this, point]() { unmountSidebarPoint(point); });
            if (!point.isEmpty()) {
                auto *copy = menu->addAction(tr("Copy path"));
                copy->setObjectName(QStringLiteral("sidebarCopyPath"));
                copy->setToolTip(point);
                connect(copy, &QAction::triggered, this, [point]() {
                    if (QClipboard *cb = QGuiApplication::clipboard()) cb->setText(point);
                });
            }
        }
    }
    if (kind == QLatin1String("bookmark")) {
        auto *remove = menu->addAction(tr("Remove bookmark"));
        remove->setObjectName(QStringLiteral("sidebarRemoveBookmark"));
        connect(remove, &QAction::triggered, this, [this, item]() {
            Locations::removeBookmark(item->data(Locations::DestinationRole).toString(),
                                      item->data(Locations::PathRole).toString());
            refreshLocations();
        });
    }
    if (!detail.isEmpty()) {
        auto *details = menu->addAction(tr("Details: %1").arg(detail));
        details->setObjectName(QStringLiteral("sidebarDetails"));
        details->setEnabled(false);
    }
    return menu;
}

void FilePane::onSidebarContextMenu(const QPoint &pos) {
    QListWidgetItem *item = m_sidebar->itemAt(pos);
    if (!item) return;
    QScopedPointer<QMenu> menu(createSidebarContextMenu(item));
    if (menu && !menu->actions().isEmpty()) menu->exec(m_sidebar->mapToGlobal(pos));
}

void FilePane::unmountSidebarPoint(const QString &point) {
    if (point.isEmpty()) return;
    const QString root = m_scanner->root();
    const bool rootInMount = !root.isEmpty()
                             && (root == point || root.startsWith(point + QLatin1Char('/')));
    if (rootInMount) m_scanner->setRoot(QString());
    QString err;
    const bool ok = RemoteMount::unmount(point, &err);
    if (!ok && !err.isEmpty()) showMessage(err);
    if (m_mountedPoint == point || rootInMount) {
        m_mountedPoint.clear();
        m_clampRoot.clear();
    }
    refreshLocations();
}

void FilePane::openConnectDialog() {
    ConnectDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted) return;
    const ConnectDialog::Spec s = dlg.spec();
    const QStringList opts = QProcess::splitCommand(s.options);
    MountResult m = RemoteMount::mount(s.destination, opts, s.remotePath);
    if (!m.ok) {
        showUnavailable(tr("%1:%2").arg(s.destination, s.remotePath), m.error);
        refreshLocations();
        return;
    }
    if (s.saveBookmark)
        Locations::addBookmark({s.label, s.destination, s.remotePath, s.options});
    openRemote(s.destination, opts, s.remotePath, s.options);
    refreshLocations();
}

void FilePane::setRemoteWorkspaceHint(const QString &destination, const QString &path) {
    m_workspaceHintDest = destination.trimmed();
    m_workspaceHintPath = path.trimmed();
}

void FilePane::showUnavailable(const QString &title, const QString &text) {
    m_previewTitle->setFullText(title);
    m_previewImage->clear();
    m_previewImage->setVisible(false);
    m_previewText->setVisible(true);
    m_previewText->setPlainText(text);
    m_pathLabel->setFullText(title);
    m_pathLabel->setToolTip(text);
    m_list->setModel(nullptr);
    m_proxy->setSourceModel(nullptr);
    m_lastError = text;
}

bool FilePane::openRemote(const QString &destination, const QStringList &sshOptions,
                          const QString &remotePath, const QString &optionsLine) {
    const QString dest = destination.trimmed();
    const QString rpath = remotePath.trimmed().isEmpty() ? QStringLiteral("/") : remotePath.trimmed();
    const QString point = RemoteMount::mountPointFor(dest, rpath);
    // Workspace change on the same host (or another host): unmount the old
    // verified mount before setting up the new one.
    if (!m_mountedPoint.isEmpty() && m_mountedPoint != point) {
        m_scanner->setRoot(QString());
        if (RemoteMount::isMounted(m_mountedPoint)) {
            QString err;
            RemoteMount::unmount(m_mountedPoint, &err);
        }
        m_mountedPoint.clear();
        m_clampRoot.clear();
    }
    const MountResult m = RemoteMount::mount(dest, sshOptions, rpath);
    if (!m.ok) {
        m_lastError = m.error;
        m_mountedPoint.clear();
        m_clampRoot.clear();
        m_remoteDest = dest;
        m_remotePath = rpath;
        showUnavailable(tr("Remote workspace unavailable"), m.error);
        m_pathLabel->setFullText(tr("%1:%2").arg(dest, rpath));
        m_pathLabel->setToolTip(m.error);
        return false;
    }
    m_lastError.clear();
    m_mountedPoint = m.localPath;
    m_clampRoot = m.localPath;
    m_remoteDest = dest;
    m_remotePath = rpath;
    m_remoteOptions = optionsLine;
    m_proxy->setSourceModel(m_model);
    m_list->setModel(m_proxy);
    navigate(m.localPath);
    m_pathLabel->setFullText(tr("%1:%2").arg(dest, rpath));
    m_pathLabel->setToolTip(tr("%1 (mounted at %2)").arg(dest, m.localPath));
    return true;
}

void FilePane::releaseRemote() {
    if (m_mountedPoint.isEmpty()) return;
    const QString point = m_mountedPoint;
    m_mountedPoint.clear();
    if (!m_clampRoot.isEmpty() && m_scanner->root().startsWith(QDir::cleanPath(m_clampRoot))) {
        const QSignalBlocker block(m_scanner);
        m_scanner->setRoot(QString());
    }
    m_clampRoot.clear();
    if (RemoteMount::isMounted(point)) {
        QString err;
        RemoteMount::unmount(point, &err);
    }
    refreshLocations();
}

void FilePane::showMessage(const QString &text) {
    m_previewText->setVisible(true);
    m_previewText->setPlainText(text);
}

void FilePane::setRoot(const QString &path) {
    if (path.isEmpty()) return;
    m_clampRoot.clear();
    navigate(path);
}

QString FilePane::root() const { return m_scanner->root(); }

void FilePane::refresh() { m_scanner->refreshNow(); }

void FilePane::focusFilter() {
    m_filter->setFocus();
    m_filter->selectAll();
}

QString FilePane::displayPathFor(const QString &localRoot) const {
    if (m_clampRoot.isEmpty() || m_remoteDest.isEmpty()) return localRoot;
    const QString rel = QDir(m_clampRoot).relativeFilePath(localRoot);
    QString base = m_remotePath.isEmpty() ? QStringLiteral("/") : m_remotePath;
    if (rel.isEmpty() || rel == QLatin1String(".")) return QStringLiteral("%1:%2").arg(m_remoteDest, base);
    if (base.endsWith(QLatin1Char('/'))) return QStringLiteral("%1:%2%3").arg(m_remoteDest, base, rel);
    return QStringLiteral("%1:%2/%3").arg(m_remoteDest, base, rel);
}

void FilePane::navigate(const QString &path) {
    if (!m_clampRoot.isEmpty()) {
        const QString clean = QDir::cleanPath(path);
        const QString root = QDir::cleanPath(m_clampRoot);
        if (clean != root && !clean.startsWith(root + QLatin1Char('/'))) return;
    }
    m_scanner->setRoot(path);
    if (!m_clampRoot.isEmpty()) m_pathLabel->setFullText(displayPathFor(path));
    else m_pathLabel->setFullText(QDir::toNativeSeparators(path));
    m_filter->clear();
    m_selectedPath.clear();
    clearPreview();
    if (m_list->model() && m_list->model()->rowCount() > 0)
        m_list->setCurrentIndex(m_list->model()->index(0, 0));
}

void FilePane::goUp() {
    // Never escape above the sshfs mount root into local app data.
    if (!m_clampRoot.isEmpty()) {
        const QString clean = QDir::cleanPath(m_scanner->root());
        const QString root = QDir::cleanPath(m_clampRoot);
        if (clean == root || !clean.startsWith(root + QLatin1Char('/'))) return;
    }
    QDir dir(m_scanner->root());
    if (!dir.cdUp()) return;
    navigate(dir.absolutePath());
}

void FilePane::onFilterChanged(const QString &text) {
    m_proxy->setFilterFixedString(text);
    if (m_proxy->rowCount() > 0) m_list->setCurrentIndex(m_proxy->index(0, 0));
}

void FilePane::onActivated(const QModelIndex &index) {
    if (!index.isValid()) return;
    const QString path = index.data(FileListModel::PathRole).toString();
    if (index.data(FileListModel::IsDirRole).toBool()) navigate(path);
    else QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void FilePane::onSelectionChanged(const QModelIndex &current, const QModelIndex &) {
    if (!current.isValid()) return;
    m_selectedPath = current.data(FileListModel::PathRole).toString();
    if (current.data(FileListModel::IsDirRole).toBool()) {
        m_previewTitle->setFullText(tr("%1 — folder").arg(current.data(FileListModel::NameRole).toString()));
        m_previewImage->clear();
        m_previewImage->setVisible(false);
        m_previewText->clear();
        return;
    }
    showPreview(m_selectedPath, current.data(FileListModel::KindRole).toString());
}

void FilePane::showPreview(const QString &path, const QString &kindHint) {
    QFileInfo info(path);
    if (!info.exists() || info.isDir()) return;
    const QString kind = kindHint.isEmpty() ? DirectoryScanner::kindOf(info.fileName(), false) : kindHint;
    m_previewTitle->setFullText(tr("%1 · %2").arg(info.fileName(), humanSize(info.size())));

    if (kind == QLatin1String("image")) {
        QPixmap pix(path);
        if (!pix.isNull()) {
            m_previewText->clear();
            m_previewText->setVisible(false);
            const int w = qMax(64, m_split->width() - Theme::instance().px(24));
            m_previewImage->setPixmap(pix.scaledToWidth(qMin(w, pix.width()), Qt::SmoothTransformation));
            m_previewImage->setVisible(true);
            return;
        }
    }
    m_previewImage->clear();
    m_previewImage->setVisible(false);
    m_previewText->setVisible(true);

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        m_previewText->setPlainText(tr("Can't read this file."));
        return;
    }
    constexpr qint64 kShow = 8192;
    const QByteArray head = f.read(kShow);
    const bool truncated = info.size() > head.size();
    if (kind == QLatin1String("text")) {
        m_previewText->setPlainText(QString::fromUtf8(head)
                                    + (truncated ? tr("\n… (showing the first %1 of %2)")
                                                       .arg(humanSize(kShow), humanSize(info.size()))
                                                 : QString()));
    } else {
        // Not text: a hex head is honest about the bytes without pretending to
        // render a format this panel doesn't know.
        QString hex;
        const int n = qMin(head.size(), 512);
        for (int i = 0; i < n; i += 16) {
            QString line = QStringLiteral("%1  ").arg(i, 8, 16, QLatin1Char('0'));
            QString ascii;
            for (int j = i; j < qMin(i + 16, n); ++j) {
                const auto c = static_cast<unsigned char>(head.at(j));
                line += QStringLiteral("%1 ").arg(c, 2, 16, QLatin1Char('0'));
                ascii += (c >= 32 && c < 127) ? QLatin1Char(char(c)) : QLatin1Char('.');
            }
            line += QStringLiteral(" ") + ascii + QLatin1Char('\n');
            hex += line;
        }
        m_previewText->setPlainText(hex + tr("\n(binary — %1 bytes)").arg(info.size()));
        m_previewText->setLineWrapMode(QPlainTextEdit::NoWrap);
    }
}

void FilePane::clearPreview() {
    m_previewTitle->setFullText(QString());
    m_previewImage->clear();
    m_previewImage->setVisible(false);
    m_previewText->setVisible(true);
    m_previewText->setPlainText(QString());
}

bool FilePane::isListed(const QString &path) const {
    const QString clean = QDir::cleanPath(path);
    for (const FileEntry &e : m_scanner->entries())
        if (QDir::cleanPath(e.path) == clean) return true;
    return false;
}

QString FilePane::previewText() const {
    return m_previewText ? m_previewText->toPlainText() : QString();
}

void FilePane::setSidebarPreferredVisible(bool visible) {
    m_sidebarPreferred = visible;
    m_sidebarForced = visible;
    updateSidebarVisibility();
}

void FilePane::toggleSidebar() {
    const bool wasVisible = m_sidebar && m_sidebar->isVisible();
    m_sidebarPreferred = !wasVisible;
    m_sidebarForced = !wasVisible;
    updateSidebarVisibility();
}

void FilePane::updateSidebarVisibility() {
    if (!m_sidebar || !m_sidebarToggle) return;
    // The sidebar stays visible with the Files panel on normal windows (the
    // tour's 1280 px window, desktop sizes). At the documented 720x480 minimum
    // the window is too narrow for chat + files + sidebar, so it steps aside
    // automatically (the toggle button still reveals it explicitly).
    const QWidget *win = window();
    const bool narrowWindow = win && win != this && win->width() < Theme::instance().px(900);
    const bool show = m_sidebarPreferred && (m_sidebarForced || !narrowWindow);
    m_sidebar->setVisible(show);
    m_sidebarToggle->setChecked(m_sidebarPreferred);
}

void FilePane::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    updateSidebarVisibility();
}

void FilePane::restyle() {
    m_sidebar->setFixedWidth(Theme::instance().px(212));
    m_sidebarToggle->setIcon(Theme::instance().icon(QStringLiteral("panel-left")));
    m_split->setSizes(m_split->sizes());
    updateSidebarVisibility();
    update();
}
