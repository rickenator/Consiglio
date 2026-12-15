#include "filepane.h"

#include "filescanner.h"
#include "remotemount.h"
#include "theme.h"
#include "uiutil.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPlainTextEdit>
#include <QPushButton>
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

}  // namespace

FilePane::FilePane(QWidget *parent) : QWidget(parent) {
    auto &t = Theme::instance();
    setObjectName(QStringLiteral("filePane"));
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(t.px(10), t.px(8), t.px(10), t.px(8));
    outer->setSpacing(t.px(6));

    // Path line: where you are, with Up / hidden / refresh / open.
    auto *bar = new QWidget(this);
    auto *bl = new QHBoxLayout(bar);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(t.px(4));
    m_up = new QPushButton(bar);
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
    bl->addWidget(m_up);
    bl->addWidget(m_pathLabel, 1);
    bl->addWidget(m_hidden);
    bl->addWidget(m_open);
    outer->addWidget(bar);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter…  (Enter opens a folder)"));
    m_filter->setClearButtonEnabled(true);
    ui::describe(m_filter, tr("Filter files"));
    outer->addWidget(m_filter);

    m_split = new QSplitter(Qt::Vertical, this);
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
        m_pathLabel->setFullText(QDir::toNativeSeparators(m_scanner->root()));
        m_pathLabel->setToolTip(m_scanner->error().isEmpty() ? m_scanner->root() : m_scanner->error());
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
    connect(m_hidden, &QPushButton::toggled, this, [this](bool on) {
        m_scanner->setShowHidden(on);
        m_hidden->setIcon(Theme::instance().icon(on ? "eye" : "eye"));
    });
    connect(m_open, &QPushButton::clicked, this, [this]() {
        if (m_selectedPath.isEmpty()) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_selectedPath));
    });
    connect(&Theme::instance(), &Theme::changed, this, &FilePane::restyle);
}

bool FilePane::openRemote(const QString &destination, const QStringList &sshOptions,
                          const QString &remotePath) {
    const MountResult m = RemoteMount::mount(destination, sshOptions, remotePath);
    if (!m.ok) {
        m_previewTitle->setFullText(tr("Remote workspace unavailable"));
        m_previewImage->clear();
        m_previewImage->setVisible(false);
        m_previewText->setVisible(true);
        m_previewText->setPlainText(m.error);
        m_list->setModel(nullptr);
        m_pathLabel->setFullText(tr("%1:%2").arg(destination, remotePath));
        m_pathLabel->setToolTip(m.error);
        m_proxy->setSourceModel(nullptr);
        return false;
    }
    m_proxy->setSourceModel(m_model);
    m_list->setModel(m_proxy);
    navigate(m.localPath);
    m_pathLabel->setFullText(tr("%1:%2").arg(destination, remotePath));
    m_pathLabel->setToolTip(tr("%1 (mounted at %2)").arg(destination, m.localPath));
    return true;
}

void FilePane::showMessage(const QString &text) {
    m_previewText->setVisible(true);
    m_previewText->setPlainText(text);
}

void FilePane::setRoot(const QString &path) {
    if (path.isEmpty()) return;
    navigate(path);
}

QString FilePane::root() const { return m_scanner->root(); }

void FilePane::refresh() { m_scanner->refreshNow(); }

void FilePane::focusFilter() {
    m_filter->setFocus();
    m_filter->selectAll();
}

void FilePane::navigate(const QString &path) {
    m_scanner->setRoot(path);
    m_pathLabel->setFullText(QDir::toNativeSeparators(path));
    m_filter->clear();
    m_selectedPath.clear();
    clearPreview();
    if (m_list->model()->rowCount() > 0) m_list->setCurrentIndex(m_list->model()->index(0, 0));
}

void FilePane::goUp() {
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

void FilePane::restyle() { m_split->setSizes(m_split->sizes()); update(); }
