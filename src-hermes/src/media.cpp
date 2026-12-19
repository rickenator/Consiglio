#include "media.h"

#include "theme.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSlider>
#include <QStyle>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <climits>

#ifdef CONSIGLIO_HAS_MULTIMEDIA
#include <QMediaContent>
#include <QMediaPlayer>
#include <QVideoWidget>
#endif

namespace {

constexpr qint64 kMaxImageFileBytes = 64LL * 1024 * 1024;
constexpr int kMaxDecodedEdge = 1600;

Theme &theme() { return Theme::instance(); }

QString cleanCandidate(QString s) {
    s = s.trimmed();
    while (s.size() >= 2 && ((s.startsWith('`') && s.endsWith('`')) || (s.startsWith('"') && s.endsWith('"'))
                             || (s.startsWith('\'') && s.endsWith('\''))))
        s = s.mid(1, s.size() - 2).trimmed();
    if (s.startsWith('<') && s.endsWith('>')) s = s.mid(1, s.size() - 2).trimmed();
    while (s.endsWith('.') || s.endsWith(',') || s.endsWith(';') || s.endsWith(':'))
        s.chop(1);
    return s;
}

bool candidateHasMediaExtension(const QString &s) {
    static const QRegularExpression re(
        QStringLiteral("\\.(?:png|jpe?g|gif|webp|bmp|svgz?|mp4|webm|mov|mkv|avi|m4v)$"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(s).hasMatch();
}

const QSet<QString> &videoExtensions() {
    static const QSet<QString> exts = {
        QStringLiteral("mp4"), QStringLiteral("webm"), QStringLiteral("mov"),
        QStringLiteral("mkv"), QStringLiteral("avi"), QStringLiteral("m4v"),
    };
    return exts;
}

bool isVideoExtension(const QString &ext) {
    return videoExtensions().contains(ext.toLower());
}

bool isImageExtension(const QString &ext) {
    static const QSet<QString> exts = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("gif"), QStringLiteral("webp"), QStringLiteral("bmp"),
        QStringLiteral("svg"), QStringLiteral("svgz"),
    };
    return exts.contains(ext.toLower());
}

QString scaleLabel(qint64 bytes) {
    if (bytes >= 1024LL * 1024 * 1024)
        return QStringLiteral("%1 GB").arg(double(bytes) / (1024.0 * 1024 * 1024), 0, 'f', 1);
    if (bytes >= 1024LL * 1024)
        return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024), 0, 'f', 1);
    if (bytes >= 1024) return QStringLiteral("%1 KB").arg(bytes / 1024);
    return QStringLiteral("%1 B").arg(bytes);
}

} // namespace

namespace media {

Kind kindForMime(const QString &mimeType) {
    const QString m = mimeType.trimmed().toLower();
    if (m.startsWith(QLatin1String("image/"))) return Kind::Image;
    if (m.startsWith(QLatin1String("video/"))) return Kind::Video;
    return Kind::None;
}

Kind kindForPath(const QString &path) {
    if (path.isEmpty()) return Kind::None;
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return Kind::None;
    const QString ext = fi.suffix().toLower();
    if (isVideoExtension(ext)) return Kind::Video;
    if (isImageExtension(ext)) {
        // Confirm the image plugin can actually decode it.
        QImageReader reader(path);
        return reader.canRead() ? Kind::Image : Kind::None;
    }
    return Kind::None;
}

QString resolveLocalPath(const QString &ref, const QString &baseDir) {
    QString s = cleanCandidate(ref);
    if (s.isEmpty()) return QString();
    if (s.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QUrl url(s);
        if (!url.isValid() || !url.isLocalFile()) return QString();
        s = url.toLocalFile();
    } else {
        // A Windows drive path ("C:/..." or "C:\...") looks like a URL scheme
        // to QUrl ("c"); it is still a local path, not a remote resource.
        const bool drivePath = s.size() >= 3 && s.at(0).isLetter() && s.at(1) == QLatin1Char(':')
                               && (s.at(2) == QLatin1Char('/') || s.at(2) == QLatin1Char('\\'));
        if (!drivePath) {
            const QUrl url(s);
            if (url.isValid() && !url.scheme().isEmpty())
                return QString(); // http/https and other remote schemes are not fetched here
        }
    }
    if (s.startsWith(QLatin1String("~/"))) s = QDir::homePath() + s.mid(1);
    QString abs;
    if (QDir::isAbsolutePath(s)) abs = QDir::cleanPath(s);
    else if (!baseDir.isEmpty()) abs = QDir::cleanPath(QDir(baseDir).absoluteFilePath(s));
    else abs = QDir::cleanPath(QDir::current().absoluteFilePath(s));
    const QFileInfo fi(abs);
    if (!fi.exists() || !fi.isFile()) return QString();
    return QDir::cleanPath(fi.absoluteFilePath());
}

QStringList markdownImageSources(const QString &text) {
    static const QRegularExpression re(QStringLiteral(
        "!\\[[^\\]]*\\]\\(\\s*<?([^)\\s>]+)>?(?:\\s+[\"'][^\"']*[\"'])?\\s*\\)"));
    QStringList out;
    auto it = re.globalMatch(text);
    while (it.hasNext()) out << it.next().captured(1);
    return out;
}

QImage loadImage(const QString &path, int maxW, int maxH, QString *error) {
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) {
        if (error) *error = QObject::tr("File not found");
        return QImage();
    }
    if (fi.size() > kMaxImageFileBytes) {
        if (error) *error = QObject::tr("Image is too large to display");
        return QImage();
    }
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize sz = reader.size();
    if (sz.isValid() && (sz.width() > maxW || sz.height() > maxH))
        reader.setScaledSize(sz.scaled(maxW, maxH, Qt::KeepAspectRatio));
    QImage img = reader.read();
    if (img.isNull() && error) *error = reader.errorString();
    return img;
}

QImage decodeImageBytes(const QByteArray &bytes, int maxEdge, QString *error) {
    if (bytes.isEmpty()) {
        if (error) *error = QObject::tr("Empty image data");
        return QImage();
    }
    if (bytes.size() > 32 * 1024 * 1024) {
        if (error) *error = QObject::tr("Image data is too large");
        return QImage();
    }
    QImage img;
    if (!img.loadFromData(bytes)) {
        if (error) *error = QObject::tr("Unsupported image data");
        return QImage();
    }
    if (img.width() > maxEdge || img.height() > maxEdge)
        img = img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return img;
}

QImage placeholderImage(int width) {
    const auto &tk = Theme::instance().tokens();
    QImage img(qMax(120, width), 64, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(tk.borderStrong, 1));
    p.setBrush(tk.surface);
    p.drawRoundedRect(img.rect().adjusted(1, 1, -1, -1), 8, 8);
    p.setPen(tk.textMuted);
    p.drawText(img.rect(), Qt::AlignCenter, QObject::tr("Image unavailable"));
    return img;
}

QList<Item> references(const QString &text, const QString &baseDir, int maxCount) {
    QList<Item> out;
    QSet<QString> seen;
    auto addCandidate = [&](const QString &raw) {
        if ((int)out.size() >= maxCount) return;
        const QString candidate = cleanCandidate(raw);
        if (candidate.isEmpty()) return;
        if (!candidateHasMediaExtension(candidate)) return;
        const QString path = resolveLocalPath(candidate, baseDir);
        if (path.isEmpty()) return;
        const Kind kind = kindForPath(path);
        if (kind == Kind::None) return;
        const QString key = QFileInfo(path).canonicalFilePath().isEmpty()
                                ? path : QFileInfo(path).canonicalFilePath();
        if (seen.contains(key)) return;
        seen.insert(key);
        Item item;
        item.source = Item::File;
        item.path = path;
        item.kind = kind;
        out.append(item);
    };

    // 1. Markdown destinations (images and links).
    static const QRegularExpression mdRe(QStringLiteral(
        "!?\\[[^\\]]*\\]\\(\\s*<?([^)\\s>]+)>?(?:\\s+[\"'][^\"']*[\"'])?\\s*\\)"));
    for (auto it = mdRe.globalMatch(text); it.hasNext() && (int)out.size() < maxCount;)
        addCandidate(it.next().captured(1));

    // 2. Backtick-quoted paths.
    static const QRegularExpression tickRe(QStringLiteral("`([^`\\n]+)`"));
    for (auto it = tickRe.globalMatch(text); it.hasNext() && (int)out.size() < maxCount;)
        addCandidate(it.next().captured(1));

    // 3. Bare paths ending in a known media extension.
    static const QRegularExpression pathRe(QStringLiteral(
        "(?<![\\w/])(?:file://)?(?:~/|[A-Za-z]:[\\\\/]|\\.{1,2}/|/)?[^\\s`\"'<>()\\[\\]]+"
        "\\.(?:png|jpe?g|gif|webp|bmp|svgz?|mp4|webm|mov|mkv|avi|m4v)(?![\\w])"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto it = pathRe.globalMatch(text); it.hasNext() && (int)out.size() < maxCount;)
        addCandidate(it.next().captured(0));
    return out;
}

} // namespace media

// ─── MediaView ─────────────────────────────────────────────────────────────

MediaView::MediaView(const media::Item &item, QWidget *parent)
    : QFrame(parent), m_item(item) {
    setObjectName(QStringLiteral("mediaCard"));
    setFrameShape(QFrame::NoFrame);
    setAttribute(Qt::WA_StyledBackground);
    setCursor(Qt::PointingHandCursor);
    setToolTip(item.source == media::Item::File ? item.path : tr("Embedded image"));
    setAccessibleName(item.kind == media::Kind::Video ? tr("Inline video") : tr("Inline image"));
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(theme().px(4), theme().px(4), theme().px(4), theme().px(4));
    m_layout->setSpacing(theme().px(6));

    switch (item.kind) {
        case media::Kind::Image: setupImage(); break;
        case media::Kind::Video: setupVideo(); break;
        default: setupFallback(); break;
    }
}

MediaView::~MediaView() = default;

void MediaView::setupFallback() {
    auto *row = new QHBoxLayout();
    row->setContentsMargins(theme().px(8), theme().px(6), theme().px(8), theme().px(6));
    auto *icon = new QLabel(this);
    icon->setPixmap(theme().pixmap(QStringLiteral("play"), theme().px(16)));
    row->addWidget(icon);
    auto *name = new QLabel(this);
    const QFileInfo fi(m_item.path);
    name->setObjectName(QStringLiteral("mediaFallbackText"));
    name->setText(fi.fileName().isEmpty() ? tr("Media") : fi.fileName());
    name->setToolTip(m_item.path);
    row->addWidget(name, 1);
    auto *open = new QPushButton(tr("Open"), this);
    open->setObjectName(QStringLiteral("mediaOpenButton"));
    open->setCursor(Qt::PointingHandCursor);
    connect(open, &QPushButton::clicked, this, [this]() { openExternally(); });
    row->addWidget(open);
    m_layout->addLayout(row);
    setObjectName(QStringLiteral("mediaFallback"));
    setCursor(Qt::ArrowCursor);
}

void MediaView::setupImage() {
    if (m_item.source == media::Item::Memory) {
        m_original = m_item.image;
        m_originalTried = true;
    }
    setObjectName(QStringLiteral("mediaImage"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_image = new QLabel(this);
    m_image->setObjectName(QStringLiteral("mediaImageLabel"));
    m_image->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_image->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_layout->addWidget(m_image);
    rescaleImage();
}

void MediaView::rescaleImage() {
    if (!m_image) return;
    if (!m_originalTried && m_item.source == media::Item::File) {
        m_originalTried = true;
        m_original = media::loadImage(m_item.path, 2048, 2048);
    }
    if (m_original.isNull()) {
        const QFileInfo fi(m_item.path);
        m_image->setPixmap(QPixmap::fromImage(media::placeholderImage(theme().px(240))));
        m_image->setAccessibleName(tr("Image unavailable: %1").arg(fi.fileName()));
        return;
    }
    const QMargins cm = m_layout->contentsMargins();
    const int chrome = cm.left() + cm.right();
    const int availW = qMax(theme().px(120),
                            qMin(width() > 0 ? width() - chrome : theme().px(630), theme().px(720)));
    const int availH = theme().px(420);
    QSize target = m_original.size().scaled(availW, availH, Qt::KeepAspectRatio);
    if (target.width() < 1 || target.height() < 1) return;
    const QPixmap pm = QPixmap::fromImage(
        m_original.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    m_image->setPixmap(pm);
    m_image->setFixedSize(pm.size());
    const int cardW = pm.width() + m_layout->contentsMargins().left() + m_layout->contentsMargins().right();
    const int cardH = pm.height() + m_layout->contentsMargins().top() + m_layout->contentsMargins().bottom();
    setFixedSize(cardW, cardH);
    m_lastWidth = width();
    updateGeometry();
}

void MediaView::setupVideo() {
    if (m_item.source == media::Item::File) {
        if (!QFileInfo::exists(m_item.path)) {
            setupFallback();
            return;
        }
    }
#ifdef CONSIGLIO_HAS_MULTIMEDIA
    if (m_item.source == media::Item::File) {
        setObjectName(QStringLiteral("mediaVideo"));
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        setFixedWidth(theme().px(440));
        m_playable = true;
        auto *title = new QLabel(this);
        title->setObjectName(QStringLiteral("mediaVideoTitle"));
        const QFileInfo fi(m_item.path);
        title->setText(QStringLiteral("%1 · %2").arg(fi.fileName(), scaleLabel(fi.size())));
        title->setToolTip(m_item.path);
        title->setContentsMargins(theme().px(4), theme().px(2), theme().px(4), 0);
        m_layout->addWidget(title);
        m_videoBox = new QWidget(this);
        auto *vl = new QVBoxLayout(m_videoBox);
        vl->setContentsMargins(0, 0, 0, 0);
        vl->setSpacing(theme().px(4));
        m_video = new QVideoWidget(m_videoBox);
        m_video->setObjectName(QStringLiteral("mediaVideoSurface"));
        m_video->setMinimumHeight(theme().px(200));
        m_video->setMaximumHeight(theme().px(420));
        m_video->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        vl->addWidget(m_video);
        m_layout->addWidget(m_videoBox);

        m_player = new QMediaPlayer(this);
        m_player->setVideoOutput(m_video);
        m_player->setMedia(QMediaContent(QUrl::fromLocalFile(m_item.path)));

        appendPlaybackRow();
        connect(m_player, &QMediaPlayer::stateChanged, this, [this](QMediaPlayer::State st) {
            if (!m_playBtn) return;
            const bool playing = st == QMediaPlayer::PlayingState;
            m_playBtn->setIcon(theme().icon(playing ? QStringLiteral("pause") : QStringLiteral("play")));
            m_playBtn->setToolTip(playing ? tr("Pause") : tr("Play"));
        });
        connect(m_player, &QMediaPlayer::durationChanged, this, [this](qint64 dur) {
            if (m_slider) m_slider->setRange(0, int(qMin<qint64>(qMax<qint64>(0, dur), INT_MAX)));
            updateTimeLabel();
        });
        connect(m_player, &QMediaPlayer::positionChanged, this, [this](qint64 pos) {
            if (m_slider && !m_slider->isSliderDown())
                m_slider->setValue(int(qMin<qint64>(qMax<qint64>(0, pos), INT_MAX)));
            updateTimeLabel();
        });
        connect(m_player, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus st) {
            if (st == QMediaPlayer::InvalidMedia && m_error) {
                m_error->setText(tr("Video could not be played here — use Open externally."));
                m_error->setVisible(true);
            }
        });
        fitVideo();
        return;
    }
#endif
    setupFallback();
}

void MediaView::appendPlaybackRow() {
    auto *row = new QHBoxLayout();
    row->setContentsMargins(theme().px(4), 0, theme().px(4), theme().px(2));
    row->setSpacing(theme().px(6));
    m_playBtn = new QToolButton(this);
    m_playBtn->setObjectName(QStringLiteral("mediaPlayButton"));
    m_playBtn->setCursor(Qt::PointingHandCursor);
    m_playBtn->setIcon(theme().icon(QStringLiteral("play")));
    m_playBtn->setIconSize(QSize(theme().px(16), theme().px(16)));
    m_playBtn->setToolTip(tr("Play"));
    m_playBtn->setAccessibleName(tr("Play video"));
    connect(m_playBtn, &QToolButton::clicked, this, [this]() { togglePlayback(); });
    row->addWidget(m_playBtn);
    m_slider = new QSlider(Qt::Horizontal, this);
    m_slider->setObjectName(QStringLiteral("mediaSlider"));
    m_slider->setRange(0, 0);
    connect(m_slider, &QSlider::sliderMoved, this, [this](int v) {
        if (m_player) m_player->setPosition(v);
    });
    row->addWidget(m_slider, 1);
    m_timeLabel = new QLabel(QStringLiteral("0:00"), this);
    m_timeLabel->setObjectName(QStringLiteral("mediaTime"));
    row->addWidget(m_timeLabel);
    auto *open = new QToolButton(this);
    open->setObjectName(QStringLiteral("mediaOpenButton"));
    open->setText(tr("Open"));
    open->setToolTip(tr("Open in the system player"));
    open->setCursor(Qt::PointingHandCursor);
    connect(open, &QToolButton::clicked, this, [this]() { openExternally(); });
    row->addWidget(open);
    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("mediaError"));
    m_error->setVisible(false);
    m_error->setWordWrap(true);
    m_layout->addLayout(row);
    m_layout->addWidget(m_error);
}

void MediaView::fitVideo() {
#ifdef CONSIGLIO_HAS_MULTIMEDIA
    if (!m_video) return;
    const int w = width() > 0 ? width() : theme().px(440);
    const int h = qBound(theme().px(130), (w * 9) / 16, theme().px(220));
    m_video->setFixedHeight(h);
#endif
}

void MediaView::togglePlayback() {
#ifdef CONSIGLIO_HAS_MULTIMEDIA
    if (!m_player) return;
    if (m_player->state() == QMediaPlayer::PlayingState) m_player->pause();
    else m_player->play();
#endif
}

void MediaView::updateTimeLabel() {
#ifdef CONSIGLIO_HAS_MULTIMEDIA
    if (!m_timeLabel || !m_player) return;
    auto fmt = [](qint64 ms) {
        const qint64 s = qMax<qint64>(0, ms) / 1000;
        return QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
    };
    m_timeLabel->setText(fmt(m_player->position()) + QLatin1Char('/') + fmt(m_player->duration()));
#endif
}

void MediaView::openExternally() {
    if (m_item.path.isEmpty()) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_item.path));
}

void MediaView::resizeEvent(QResizeEvent *event) {
    QFrame::resizeEvent(event);
    if (m_item.kind == media::Kind::Image) rescaleImage();
    else if (m_item.kind == media::Kind::Video) fitVideo();
}

QSize MediaView::sizeHint() const {
    if (m_item.kind == media::Kind::Image && !m_original.isNull()) {
        const int availW = qMax(theme().px(120), qMin(width() > 0 ? width() - theme().px(8) : theme().px(640),
                                                  theme().px(720)));
        const QSize s = m_original.size().scaled(availW, theme().px(420), Qt::KeepAspectRatio);
        return QSize(s.width() + theme().px(8), s.height() + theme().px(8));
    }
    if (m_item.kind == media::Kind::Video && m_playable)
        return QSize(theme().px(440), theme().px(280));
    return QSize(theme().px(260), theme().px(44));
}

QSize MediaView::minimumSizeHint() const {
    return QSize(theme().px(120), theme().px(32));
}

void MediaView::mouseDoubleClickEvent(QMouseEvent *event) {
    QFrame::mouseDoubleClickEvent(event);
    openExternally();
}

void MediaView::contextMenuEvent(QContextMenuEvent *event) {
    QMenu menu(this);
    if (!m_item.path.isEmpty()) {
        QAction *open = menu.addAction(tr("Open externally"));
        connect(open, &QAction::triggered, this, [this]() { openExternally(); });
        QAction *copy = menu.addAction(tr("Copy path"));
        connect(copy, &QAction::triggered, this, [this]() {
            QApplication::clipboard()->setText(m_item.path);
        });
    } else {
        QAction *copy = menu.addAction(tr("Copy image"));
        connect(copy, &QAction::triggered, this, [this]() {
            QApplication::clipboard()->setImage(m_original);
        });
    }
    menu.exec(event->globalPos());
}

void MediaView::restyle() {
    if (m_playBtn) {
#ifdef CONSIGLIO_HAS_MULTIMEDIA
        const bool playing = m_player && m_player->state() == QMediaPlayer::PlayingState;
#else
        const bool playing = false;
#endif
        m_playBtn->setIcon(theme().icon(playing ? QStringLiteral("pause") : QStringLiteral("play")));
    }
    style()->unpolish(this);
    style()->polish(this);
    update();
}
