#pragma once

#include <QFrame>
#include <QImage>
#include <QList>
#include <QString>

class QLabel;
class QSlider;
class QToolButton;
class QVBoxLayout;
class QMediaPlayer;
class QVideoWidget;

// Inline media in the transcript: existing local image/video files referenced
// by agent replies or tool output, plus image content blocks carried over ACP.
// Rendering is local-only (no network fetch) and decode is bounded so a huge
// file cannot freeze the UI thread.
namespace media {

enum class Kind { None, Image, Video };

struct Item {
    enum Source { File, Memory };
    Source source = File;
    QString path;         // absolute local path for File items
    QImage image;         // decoded image for Memory items (ACP image blocks)
    QString mimeType;
    Kind kind = Kind::None;
};

// Classify a local file by its content/extension (empty/nonexistent -> None).
Kind kindForPath(const QString &path);
Kind kindForMime(const QString &mimeType);

// Resolve a path/reference against the session workspace. Accepts absolute
// paths, ~/..., relative paths (joined to baseDir), and file:// URLs. Returns
// an empty string for non-local schemes (http/https) or if the file is missing.
QString resolveLocalPath(const QString &ref, const QString &baseDir);

// Media references in text: markdown image/link destinations, backtick paths
// and bare file paths with image/video extensions. Only existing local files
// are returned, in first-seen order, deduplicated, capped at maxCount.
QList<Item> references(const QString &text, const QString &baseDir, int maxCount = 8);

// Raw destinations of markdown image embeds: ![alt](dest "title").
QStringList markdownImageSources(const QString &text);

// Load a local image scaled to fit maxW x maxH (aspect preserved, bounded
// decode via QImageReader). Returns a null image on failure.
QImage loadImage(const QString &path, int maxW, int maxH, QString *error = nullptr);

// Decode an embedded image payload (base64 image content block) with size caps.
QImage decodeImageBytes(const QByteArray &bytes, int maxEdge = 1600, QString *error = nullptr);

// A muted "Image unavailable" tile used when a referenced image cannot load.
QImage placeholderImage(int width);

} // namespace media

// A single inline media tile: a scaled image, or a video player/fallback card.
class MediaView : public QFrame {
    Q_OBJECT

public:
    explicit MediaView(const media::Item &item, QWidget *parent = nullptr);
    ~MediaView() override;

    media::Kind kind() const { return m_item.kind; }
    QString sourcePath() const { return m_item.path; }
    bool isPlayableVideo() const { return m_playable; }
    void restyle();

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;

private:
    void setupImage();
    void setupVideo();
    void setupFallback();
    void rescaleImage();
    void fitVideo();
    void appendPlaybackRow();
    void togglePlayback();
    void updateTimeLabel();
    void openExternally();

    media::Item m_item;
    QImage m_original;
    bool m_originalTried = false;
    bool m_playable = false;
    int m_lastWidth = 0;
    QLabel *m_image = nullptr;
    QWidget *m_videoBox = nullptr;
    QVideoWidget *m_video = nullptr;
    QMediaPlayer *m_player = nullptr;
    QLabel *m_error = nullptr;
    QToolButton *m_playBtn = nullptr;
    QSlider *m_slider = nullptr;
    QLabel *m_timeLabel = nullptr;
    QVBoxLayout *m_layout = nullptr;
};
