#ifndef MEDIAFRAMES_H
#define MEDIAFRAMES_H

#include <QImage>
#include <QString>
#include <QStringList>
#include <functional>

typedef struct _GstElement GstElement;
typedef struct _GstBus GstBus;
typedef struct _GstMessage GstMessage;

// Single pictures of a media file by a small pipeline of its own, away from the
// monitors: shared parts of the thumbnails (ClipThumbnailer) and the
// get_bin_frames tool.
namespace MediaFrames {

// A uridecodebin for the picture of `path`, linked to `convert` (in the same
// pipeline) when it knows its pads. hwElements: the decoder factories of the one
// device that may be used, empty = software only (nothing of a GPU is opened).
// Has to outlive the pipeline.
GstElement *videoSource(const QString &path, const QStringList *hwElements, GstElement *convert);

// Names of the video decoder elements inside the pipeline.
QString decoderNames(GstElement *pipeline);

// Opens a file once and takes pictures at any time of it, as large as it is,
// upright (rotation tag) and with square pixels. One thread.
class Reader
{
public:
    Reader(const QString &path, const QStringList &hwElements, std::function<bool()> stopped);
    ~Reader();
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;

    bool ok() const { return m_ok; }
    QString error() const { return m_error; }
    double duration() const { return m_duration; }      // seconds, 0 = a still picture / unknown
    // The frame shown at `seconds`; behind the end the last one (*clamped).
    QImage at(double seconds, bool *clamped);
    QString decoders() const;

private:
    bool settled();
    QImage seekTo(double seconds);
    QImage pull();

    QStringList m_hw;
    std::function<bool()> m_stopped;
    GstElement *m_pipeline = nullptr;
    GstElement *m_sink = nullptr;
    GstBus *m_bus = nullptr;
    double m_duration = 0;
    bool m_ok = false;
    QString m_error;
};

// All pictures of a part of a file one after the other, upright and with square pixels, as
// `caps` says (GRAY8 or BGRA, how large at most). fine: made smaller from all points, not from
// the nearest few. One thread.
class Sequence
{
public:
    Sequence(const QString &path, const QStringList &hwElements, std::function<bool()> stopped, const QString &caps, bool fine = false);
    ~Sequence();
    Sequence(const Sequence &) = delete;
    Sequence &operator=(const Sequence &) = delete;

    bool ok() const { return m_ok; }
    QString error() const { return m_error; }
    // From the picture shown at `from` up to `to` (s). fn(time, picture, cut), false = enough; the
    // picture is only there during the call; cut = it began before `from`, its time is `from`.
    bool read(double from, double to, const std::function<bool(double, const QImage &, bool)> &fn);

private:
    bool settled();
    bool isError(GstMessage *m);

    QStringList m_hw;
    std::function<bool()> m_stopped;
    GstElement *m_pipeline = nullptr, *m_sink = nullptr;
    GstBus *m_bus = nullptr;
    bool m_ok = false;
    QString m_error;
};

} // namespace MediaFrames

#endif // MEDIAFRAMES_H
