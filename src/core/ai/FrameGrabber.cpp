#include "FrameGrabber.h"
#include "FrameEncode.h"
#include "TimeFmt.h"

#include "core/TimelineEngine.h"
#include "core/edit/EditCommands.h"

#include <QDebug>
#include <QJsonArray>
#include <QLoggingCategory>
#include <QMutex>
#include <QMutexLocker>
#include <QThreadPool>

#include <cmath>

Q_LOGGING_CATEGORY(lcFrame, "gcs.mcp.frame")

namespace {

struct EncodeState {
    QMutex mutex;
    QList<FrameEncode::Result> results;
    int pending = 0;
};

constexpr int kPollMs = 20;

} // namespace

struct FrameGrabber::Job {
    quint64 id = 0;
    Request req;
    Done done;
    QPointer<TimelineEngine> eng;
    double fps = 30;

    enum Phase { BeginFrame, WaitSettle, WaitFrame, Restoring, WaitEncode, WaitCurrent, Over } phase = BeginFrame;
    int idx = 0;
    QList<Shot> shots;
    std::shared_ptr<EncodeState> enc = std::make_shared<EncodeState>();

    qint64 origMs = 0;
    bool moved = false;                  // we seeked at least once
    quint64 ourSerial = 0;               // seekSerial after OUR last seek
    qint64 targetMs = 0;
    qint64 expectFrame = 0;
    bool reseeked = false;
    bool forceSeek = false;              // the timeline changed under us: seek again even if the frame is shown
    qint64 rev0 = 0;
    bool revChanged = false;
    bool playing = false;                // user playing (no-time mode only)
    bool current = false;                // no time argument

    QElapsedTimer total, frameClock, stable, restoreClock;
    QElapsedTimer grabTimer;

    // failure to report after the playhead is back
    QString failCode, failMsg;
    // restore outcome
    bool restored = true;
    QString restoreSkipped;
    qint64 readbackMaxUs = 0;
};

FrameGrabber::FrameGrabber(EditCommands *edit, QObject *parent) : QObject(parent), m_edit(edit)
{
    m_poll.setInterval(kPollMs);
    connect(&m_poll, &QTimer::timeout, this, &FrameGrabber::tick);
}

FrameGrabber::~FrameGrabber()
{
    if (m_job) {
        if (m_job->eng) m_job->eng->setTransientSeek(false);
        m_job.reset();
    }
}

QJsonObject FrameGrabber::error(const QString &code, const QString &message, const QJsonObject &details) const
{
    return EditCommands::error(code, message, details);
}

qint64 FrameGrabber::frameOfMs(qint64 ms) const
{
    return qint64(std::floor(double(ms) * m_job->fps / 1000.0 + 1e-6));
}

qint64 FrameGrabber::frameOfPts(qint64 ptsNs) const
{
    return qint64(std::floor(double(ptsNs) * m_job->fps / 1e9 + 1e-6));
}

// Middle of the frame: an accurate paused seek stamps the shown frame with
// the seek position, so the middle is the unambiguous target at every fps.
qint64 FrameGrabber::midFrameMs(qint64 frame) const
{
    return qint64(std::floor(double(2 * frame + 1) * 500.0 / m_job->fps));
}

void FrameGrabber::grab(const Request &req, Done done)
{
    if (m_job) {
        done(error(QStringLiteral("busy"), QStringLiteral("Another preview_frame call is running."),
                   QJsonObject{{QStringLiteral("reason"), QStringLiteral("tool_running")},
                               {QStringLiteral("retryAfterMs"), 250}}));
        return;
    }
    if (!m_edit) {
        done(error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open.")));
        return;
    }
    const QString reason = m_edit->busyReason();
    static const QStringList refuse = {QStringLiteral("project_loading"), QStringLiteral("undo_restore_in_progress"),
                                       QStringLiteral("edit_in_progress"), QStringLiteral("drag_in_progress"),
                                       QStringLiteral("trim_in_progress"), QStringLiteral("gesture_in_progress")};
    if (reason == QLatin1String("no_timeline") || reason == QLatin1String("no_project")) {
        done(error(QStringLiteral("no_project"), QStringLiteral("No project / timeline is open.")));
        return;
    }
    if (refuse.contains(reason)) {
        done(error(QStringLiteral("busy"), QStringLiteral("The timeline is busy (%1); try again shortly.").arg(reason),
                   QJsonObject{{QStringLiteral("reason"), reason}, {QStringLiteral("retryAfterMs"), 250}}));
        return;
    }
    auto *eng = qobject_cast<TimelineEngine *>(m_edit->timelineEngine());
    if (!eng) {
        done(error(QStringLiteral("no_project"), QStringLiteral("No timeline engine.")));
        return;
    }
    const QString problem = eng->previewSinkProblem();
    if (!problem.isEmpty()) {
        done(error(QStringLiteral("preview_unavailable"),
                   problem == QLatin1String("native_sink")
                       ? QStringLiteral("The preview uses the native video sink (GCS_VIDEO_SINK=native): no frames can be read back.")
                       : QStringLiteral("The preview is not shown in the current workspace (open the Editing workspace)."),
                   QJsonObject{{QStringLiteral("reason"), problem}}));
        return;
    }
    if (eng->totalDuration() <= 0) {
        done(error(QStringLiteral("out_of_range"), QStringLiteral("The timeline is empty: there is no frame to look at.")));
        return;
    }
    const bool current = req.frames.isEmpty();
    if (!current && eng->isPlaying()) {
        done(error(QStringLiteral("busy"),
                   QStringLiteral("The user is playing the timeline; looking at a time would stop or disturb the playback. "
                                  "Leave out the time to get the frame shown now, or retry when playback stopped."),
                   QJsonObject{{QStringLiteral("reason"), QStringLiteral("playing")}, {QStringLiteral("retryAfterMs"), 1000}}));
        return;
    }

    m_job = std::make_unique<Job>();
    Job &j = *m_job;
    j.id = m_nextJobId++;
    j.req = req;
    j.done = std::move(done);
    j.eng = eng;
    j.fps = req.fps > 0 ? req.fps : 30;
    j.current = current;
    j.playing = eng->isPlaying();
    j.origMs = eng->position();
    j.rev0 = m_edit->revision();
    j.total.start();

    if (current && j.playing) {
        // playback shows frames continuously: read the one on screen now
        if (!grabNow(true)) return;   // answered
        // encode runs on the pool; finish() when done
        j.phase = Job::WaitEncode;
        m_poll.stop();
        onEncoded(j.id);
        return;
    }
    if (current) {
        // Paused, no time: the frame on screen. Right after an edit (or a project
        // load) the preview may still be committing / not prerolled: wait for it,
        // bounded, instead of reporting an error.
        j.phase = Job::WaitCurrent;
        j.frameClock.start();
        m_poll.start();
        tickCurrent();
        return;
    }
    eng->setTransientSeek(true);
    j.phase = Job::BeginFrame;
    beginFrame();
    if (m_job) m_poll.start();
}

void FrameGrabber::beginFrame()
{
    Job &j = *m_job;
    TimelineEngine *eng = j.eng;
    if (!eng) { failAndRestore(QStringLiteral("no_project"), QStringLiteral("The timeline went away.")); return; }
    j.frameClock.restart();
    j.stable.invalidate();
    j.reseeked = false;
    const qint64 n = j.req.frames.at(j.idx);
    j.targetMs = midFrameMs(n);
    j.phase = Job::WaitSettle;
    tick();
}

// No-time look, paused: wait (bounded) until the preview settled and has a
// frame, then read it.
void FrameGrabber::tickCurrent()
{
    Job &j = *m_job;
    TimelineEngine *eng = j.eng;
    if (!eng) { m_poll.stop(); deliver(error(QStringLiteral("no_project"), QStringLiteral("The timeline went away."))); return; }
    if (eng->previewSettled() && eng->lastCanvasPtsNs() >= 0) {
        m_poll.stop();
        j.phase = Job::WaitEncode;
        if (!grabNow(true)) return;   // answered
        onEncoded(j.id);
        return;
    }
    if (j.frameClock.elapsed() > kCurrentWaitMs) {
        m_poll.stop();
        deliver(error(QStringLiteral("busy"),
                      QStringLiteral("The preview is still being prepared (an edit or load is being applied); "
                                     "retry shortly."),
                      QJsonObject{{QStringLiteral("reason"), eng->previewSettled() ? QStringLiteral("not_prerolled")
                                                                                   : QStringLiteral("preview_updating")},
                                  {QStringLiteral("retryAfterMs"), 500}}));
    }
}

// Called every 20 ms (and once at the start of a phase).
void FrameGrabber::tick()
{
    if (!m_job) { m_poll.stop(); return; }
    Job &j = *m_job;
    TimelineEngine *eng = j.eng;
    if (j.phase == Job::Restoring) { tickRestore(); return; }
    if (j.phase == Job::WaitCurrent) { tickCurrent(); return; }
    if (j.phase == Job::WaitEncode || j.phase == Job::Over) return;
    if (!eng) { failAndRestore(QStringLiteral("no_project"), QStringLiteral("The timeline went away.")); return; }
    if (j.total.elapsed() > kTotalTimeoutMs || j.frameClock.elapsed() > kFrameTimeoutMs) {
        failAndRestore(QStringLiteral("timeout"),
                       QStringLiteral("The preview did not show the frame in time (%1 ms). The playhead was put back; "
                                      "retry, or read the timeline state first.").arg(j.frameClock.elapsed()));
        return;
    }
    if (j.moved) {
        if (eng->seekSerial() != j.ourSerial) {
            abort(QStringLiteral("interrupted"),
                  QStringLiteral("The user moved the playhead while the frame was being read; nothing was restored."),
                  QStringLiteral("user_moved"));
            return;
        }
        if (eng->isPlaying()) {
            abort(QStringLiteral("interrupted"),
                  QStringLiteral("The user started playback while the frame was being read; the playhead was not restored."),
                  QStringLiteral("user_playing"));
            return;
        }
    }
    if (j.phase == Job::WaitSettle) {
        if (!eng->previewSettled()) return;   // a commit / rebuild after an edit is still running
        const qint64 n = j.req.frames.at(j.idx);
        j.expectFrame = n;
        // Already showing the wanted frame (and the playhead is in it): no seek.
        if (!j.forceSeek && frameOfMs(eng->position()) == n && frameOfPts(eng->lastCanvasPtsNs()) == n && eng->lastCanvasPtsNs() >= 0) {
            j.phase = Job::WaitFrame;
        } else {
            j.forceSeek = false;
            eng->seek(j.targetMs, false);
            j.moved = true;
            j.ourSerial = eng->seekSerial();
            // The engine keeps the playhead inside the timeline: the frame
            // that will really be shown is the one of its (clamped) position.
            j.expectFrame = frameOfMs(eng->position());
            j.phase = Job::WaitFrame;
            return;
        }
    }
    // WaitFrame
    if (m_edit && m_edit->revision() != j.rev0) {
        j.revChanged = true;
        j.rev0 = m_edit->revision();
        if (!j.reseeked) {   // the timeline was edited under us: look again once
            j.reseeked = true;
            j.forceSeek = true;
            j.stable.invalidate();
            j.phase = Job::WaitSettle;
            return;
        }
    }
    const qint64 pts = eng->lastCanvasPtsNs();
    if (!eng->previewSettled() || pts < 0 || frameOfPts(pts) != j.expectFrame) {
        j.stable.invalidate();
        return;
    }
    if (!j.stable.isValid()) { j.stable.start(); return; }
    if (j.stable.elapsed() < std::max(double(kPollMs), 1000.0 / j.fps)) return;
    // Settled in the wanted frame for one frame duration: read it.
    if (!grabNow(false)) return;    // answered with an error (after restore)
    ++j.idx;
    if (j.idx < j.req.frames.size()) { beginFrame(); return; }
    startRestore();
}

// Reads the sink's frame into a Shot + starts its encoding on the thread
// pool. false = the call was ended (error).
bool FrameGrabber::grabNow(bool current)
{
    Job &j = *m_job;
    TimelineEngine *eng = j.eng;
    QImage img;
    qint64 pts = -1, us = 0;
    QString why;
    if (!eng || !eng->copyLastCanvasFrame(&img, &pts, &why, nullptr, &us)) {
        const QJsonObject e = error(QStringLiteral("preview_unavailable"),
                                    why == QLatin1String("not_prerolled")
                                        ? QStringLiteral("The preview has not produced a frame yet (load/play the timeline once).")
                                        : QStringLiteral("The preview frame could not be read (%1).").arg(why),
                                    QJsonObject{{QStringLiteral("reason"), why}});
        if (current) {
            deliver(e);
        } else {
            failAndRestore(QStringLiteral("preview_unavailable"), e.value(QStringLiteral("error")).toObject()
                                                                       .value(QStringLiteral("message")).toString());
        }
        return false;
    }
    j.readbackMaxUs = std::max(j.readbackMaxUs, us);
    if (us > 50000) qCWarning(lcFrame).noquote() << "preview_frame: GL readback took" << us / 1000.0 << "ms";
    else qCInfo(lcFrame).noquote() << "preview_frame: GL readback" << us / 1000.0 << "ms," << img.width() << "x" << img.height();
    Shot s;
    s.ptsFrame = frameOfPts(pts);
    s.frame = current ? s.ptsFrame : j.expectFrame;
    s.clamped = !current && j.expectFrame != j.req.frames.at(j.idx);
    s.srcW = img.width();
    s.canvasW = eng->canvasWidth();
    s.canvasH = eng->canvasHeight();
    j.shots.append(s);
    {
        QMutexLocker l(&j.enc->mutex);
        j.enc->results.append(FrameEncode::Result());
        ++j.enc->pending;
    }
    if (j.req.onImage) j.req.onImage(img, s.frame);
    const int slot = j.shots.size() - 1;
    const quint64 id = j.id;
    QPointer<FrameGrabber> self(this);
    auto enc = j.enc;
    const int maxDim = j.req.maxDimension, q = j.req.quality;
    const QString fmt = j.req.format;
    QThreadPool::globalInstance()->start([self, enc, slot, id, img, maxDim, q, fmt, compose = j.req.compose] {
        FrameEncode::Result r = compose ? FrameEncode::encode(compose(img), 1 << 20, fmt, q) : FrameEncode::encode(img, maxDim, fmt, q);
        {
            QMutexLocker l(&enc->mutex);
            enc->results[slot] = std::move(r);
            --enc->pending;
        }
        if (FrameGrabber *o = self.data())
            QMetaObject::invokeMethod(o, [self, id] { if (self) self->onEncoded(id); }, Qt::QueuedConnection);
    });
    return true;
}

void FrameGrabber::startRestore()
{
    Job &j = *m_job;
    TimelineEngine *eng = j.eng;
    j.phase = Job::Restoring;
    j.restoreClock.restart();
    if (!j.moved || !eng) { j.restored = true; finish(); return; }
    if (!j.req.restorePlayhead) {
        j.restored = false;
        j.restoreSkipped = QStringLiteral("disabled");
        finish();
        return;
    }
    if (eng->seekSerial() != j.ourSerial) {
        j.restored = false;
        j.restoreSkipped = QStringLiteral("user_moved");
        finish();
        return;
    }
    if (eng->isPlaying()) {
        j.restored = false;
        j.restoreSkipped = QStringLiteral("user_playing");
        finish();
        return;
    }
    // Already within half a frame of where it was (single frame at the playhead).
    if (std::llabs(eng->position() - j.origMs) * j.fps < 500.0 && eng->previewSettled()) {
        j.restored = true;
        finish();
        return;
    }
    eng->seek(j.origMs, false);
    j.ourSerial = eng->seekSerial();
    m_poll.start();
}

void FrameGrabber::tickRestore()
{
    Job &j = *m_job;
    TimelineEngine *eng = j.eng;
    if (!eng) { j.restored = false; finish(); return; }
    if (eng->seekSerial() != j.ourSerial) {
        j.restored = false;
        j.restoreSkipped = QStringLiteral("user_moved");
        finish();
        return;
    }
    if (eng->previewSettled() || j.restoreClock.elapsed() > kRestoreTimeoutMs) {
        if (!eng->previewSettled()) qCWarning(lcFrame) << "preview_frame: restore seek did not settle within 3 s";
        j.restored = true;
        finish();
    }
}

void FrameGrabber::failAndRestore(const QString &code, const QString &message)
{
    Job &j = *m_job;
    if (!j.failCode.isEmpty()) return;
    j.failCode = code;
    j.failMsg = message;
    startRestore();
}

// The user took over (moved the playhead / pressed play): answer now, restore nothing.
void FrameGrabber::abort(const QString &code, const QString &message, const QString &reason)
{
    Job &j = *m_job;
    j.failCode = code;
    j.failMsg = message;
    j.restored = false;
    j.restoreSkipped = reason;
    finish();
}

void FrameGrabber::finish()
{
    Job &j = *m_job;
    m_poll.stop();
    if (j.eng) j.eng->setTransientSeek(false);
    if (!j.failCode.isEmpty()) {
        QJsonObject d{{QStringLiteral("playheadRestored"), j.restored}};
        if (!j.restoreSkipped.isEmpty()) d.insert(QStringLiteral("restoreSkippedReason"), j.restoreSkipped);
        deliver(error(j.failCode, j.failMsg, d));
        return;
    }
    j.phase = Job::WaitEncode;
    onEncoded(j.id);
}

void FrameGrabber::deliver(const QJsonObject &r)
{
    if (!m_job) return;
    Done d = std::move(m_job->done);
    m_poll.stop();
    m_job.reset();
    if (d) d(r);
}

// An encode finished (or finish() checks): answer once the job is in
// WaitEncode and every image is encoded.
void FrameGrabber::onEncoded(quint64 jobId)
{
    if (!m_job || m_job->id != jobId || m_job->phase != Job::WaitEncode) return;
    Job &j = *m_job;
    {
        QMutexLocker l(&j.enc->mutex);
        if (j.enc->pending > 0) return;
    }
    TimelineEngine *eng = j.eng;
    QJsonArray frames, content;
    qint64 totalBytes = 0;
    const double fps = j.fps;
    for (int i = 0; i < j.shots.size(); ++i) {
        const FrameEncode::Result &r = j.enc->results.at(i);
        if (!r.ok) {
            deliver(error(r.error.isEmpty() ? QStringLiteral("encode_failed") : r.error,
                          QStringLiteral("The frame could not be encoded as %1.").arg(j.req.format)));
            return;
        }
        const Shot &s = j.shots.at(i);
        totalBytes += r.bytes.size();
        QJsonObject f{
            {QStringLiteral("time_s"), TimeFmt::secondsOfFrame(s.frame, fps)},
            {QStringLiteral("time_tc"), TimeFmt::timecodeOfFrame(s.frame, fps)},
            {QStringLiteral("frame"), double(s.frame)},
            {QStringLiteral("ptsFrame"), double(s.ptsFrame)},
            {QStringLiteral("width"), r.width},
            {QStringLiteral("height"), r.height},
            {QStringLiteral("canvasWidth"), s.canvasW},
            {QStringLiteral("canvasHeight"), s.canvasH},
            {QStringLiteral("clamped"), s.clamped},
            {QStringLiteral("bytes"), r.bytes.size()},
        };
        frames.append(f);
        content.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                                   {QStringLiteral("data"), QString::fromLatin1(r.bytes.toBase64())},
                                   {QStringLiteral("mimeType"), r.mimeType}});
    }
    if (totalBytes > kMaxInlineBytes) {
        deliver(error(QStringLiteral("too_large"),
                      QStringLiteral("The images are %1 MiB together (limit 8 MiB). Ask for format jpeg, a smaller "
                                     "maxDimension or fewer frames.").arg(double(totalBytes) / (1024.0 * 1024.0), 0, 'f', 1)));
        return;
    }
    // The preview's own resolution divider (the user's half / quarter
    // preview): project canvas width / the width the sink delivered.
    int scale = 1;
    const Shot &first = j.shots.first();
    if (first.canvasW > 0 && first.srcW > 0) scale = std::max(1, int(std::lround(double(first.canvasW) / first.srcW)));
    QJsonObject out{
        {QStringLiteral("ok"), true},
        {QStringLiteral("frames"), frames},
        {QStringLiteral("fps"), fps},
        {QStringLiteral("fpsText"), QString::number(fps, 'g', 10)},
        {QStringLiteral("format"), j.req.format},
        {QStringLiteral("previewScale"), scale},
        {QStringLiteral("limitedByPreviewScale"), scale > 1},
        {QStringLiteral("glTimeline"), eng ? eng->glMode() : false},
        {QStringLiteral("readback"), QStringLiteral("gl")},
        {QStringLiteral("playing"), j.current ? j.playing : false},
        {QStringLiteral("playheadRestored"), j.restored},
        {QStringLiteral("revision"), double(m_edit ? m_edit->revision() : 0)},
        {QStringLiteral("revisionChanged"), j.revChanged || (m_edit && m_edit->revision() != j.rev0)},
        {QStringLiteral("_content"), content},
    };
    if (!j.restoreSkipped.isEmpty()) out.insert(QStringLiteral("restoreSkippedReason"), j.restoreSkipped);
    deliver(out);
}
