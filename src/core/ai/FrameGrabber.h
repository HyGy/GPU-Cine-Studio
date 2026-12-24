#ifndef FRAMEGRABBER_H
#define FRAMEGRABBER_H

#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>

#include <functional>
#include <memory>

class EditCommands;
class TimelineEngine;

// The preview_frame tool's engine side (MCP): looks at frames of the live
// preview and puts the playhead back. One job at a time (the registry
// serialises Exclusive tools; a second job is refused with `busy`).
//
// Source = the preview sink's last-sample (TimelineEngine::copyLastCanvasFrame,
// the GL download qml6glsink allows in every mode); the playhead is moved with
// the engine's own accurate seek to the middle of the frame, completion is
// polled (20 ms: previewSettled() and the sink's PTS in the wanted frame, then
// one more frame duration) - nothing in the engine's seek / ASYNC_DONE path is
// touched. No GStreamer calls here, no undo step, no revision change (the
// playhead is not part of the model); scaling / encoding runs on the thread
// pool. All on the GUI thread, no nested event loops.
class FrameGrabber : public QObject {
    Q_OBJECT
public:
    struct Request {
        QList<qint64> frames;        // timeline frames; empty = the frame shown now (no seek)
        int maxDimension = 768;
        QString format = QStringLiteral("jpeg");
        int quality = 85;
        bool restorePlayhead = true;
        double fps = 30;             // project frame rate
        // The whole frame as read (GUI thread), before it is scaled.
        std::function<void(const QImage &rgba, qint64 frame)> onImage;
        // Makes the picture to encode from the whole frame (pool thread);
        // maxDimension is then its own business.
        std::function<QImage(const QImage &rgba)> compose;
    };
    // Result object: {ok:true, frames:[...], ..., _content:[image items]} or
    // {ok:false, error:{...}} (EditCommands convention).
    using Done = std::function<void(const QJsonObject &)>;

    explicit FrameGrabber(EditCommands *edit, QObject *parent = nullptr);
    ~FrameGrabber() override;

    void grab(const Request &req, Done done);
    bool active() const { return bool(m_job); }

    static constexpr int kFrameTimeoutMs = 4000;
    static constexpr int kTotalTimeoutMs = 20000;
    static constexpr int kRestoreTimeoutMs = 3000;
    static constexpr int kCurrentWaitMs = 3000;   // no-time look: wait for the preview to settle / preroll
    static constexpr qint64 kMaxInlineBytes = 8LL * 1024 * 1024;   // encoded images, all frames

private:
    struct Job;
    struct Shot {
        qint64 frame = 0;       // frame looked at (after clamping)
        qint64 ptsFrame = 0;
        bool clamped = false;
        int canvasW = 0, canvasH = 0;   // project canvas
        int srcW = 0;                   // width the sink delivered
    };

    void tick();
    void tickCurrent();
    void beginFrame();
    bool grabNow(bool current);
    void startRestore();
    void tickRestore();
    void failAndRestore(const QString &code, const QString &message);
    void abort(const QString &code, const QString &message, const QString &reason);
    void finish();
    void deliver(const QJsonObject &r);
    void onEncoded(quint64 jobId);
    qint64 frameOfMs(qint64 ms) const;
    qint64 frameOfPts(qint64 ptsNs) const;
    qint64 midFrameMs(qint64 frame) const;
    QJsonObject error(const QString &code, const QString &message, const QJsonObject &details = {}) const;

    QPointer<EditCommands> m_edit;
    QTimer m_poll;
    std::unique_ptr<Job> m_job;
    quint64 m_nextJobId = 1;
};

#endif // FRAMEGRABBER_H
