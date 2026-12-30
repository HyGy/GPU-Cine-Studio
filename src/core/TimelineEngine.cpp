//===== core/TimelineEngine.cpp =====
#include "TimelineEngine.h"
#include "SeekFrame.h"
#include "PictureBuffers.h"
#include "NodeThumbs.h"
#include <QJsonDocument>
#include <QJsonObject>
#include "MediaAvailability.h"
#include "FrameRate.h"
#include "ClipBuilder.h"
#include "NestedSource.h"
#include "ClipEffects.h"
#include "CutLayer.h"
#include "ObjectLinks.h"
#include "TitleClips.h"
#include "GesTransitions.h"
#include "TimeConv.h"
#include "AssetLoader.h"
#include "GlDisplay.h"
#include "Qml6GLSink.h"
#include "GlTimeline.h"
#include "GstElementDiscovery.h"
#include <QDebug>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <limits>
#include <QSettings>
#include "ProjectSettings.h"
#include <QFileInfo>
#include <QDateTime>
#include <QElapsedTimer>
#include <QSet>
#include <QUrl>
#include <QFile>
#include <gst/video/video.h>


// Dead-reckoning: ha a pipeline és a DR eltérése meghaladja ezt a küszöböt,
// azonnali anchor reset történik. A seekek már külön kezelve vannak
// (m_isSeeking flag), ezért itt csak valódi loop/EOS ugrásokat kell
// elkapni. Az NLE transition határoknál a pipeline ~200-300ms-os
// hamis pozíció-ugrásokat jelent — ezeket a smoothing nyeli el.
static constexpr qint64 DR_SEEK_THRESHOLD_MS = 500;
static constexpr double MAX_LEAD_MS = 200.0;   // playhead ahead of a stalled pipeline

// Hidden, engine-owned metering effect metadata key (stage C2). Effects
// carrying this key are NOT part of the clip's effect list in QML/project
// files; anything enumerating a clip's top effects must skip them.
static constexpr const char *kMeterMetaKey = "gcs-internal-meter";
// Hidden, engine-owned pan effect metadata key (stage C3).
static constexpr const char *kPanMetaKey = "gcs-internal-pan";

// A GStreamer element name (and GES parse-description token) may only
// contain letters, digits, '_' and '-'. App-generated clip ids
// ("clip_a_<ms>", "clip_v_<ms>", "title_<ms>", "syn_<ms>_<i>") already
// comply; a hand-edited project file could contain anything, so sanitize
// and map the name back to the real id in busCallback().
static QString meterElementName(const QString &clipId)
{
    QString s = clipId;
    for (int i = 0; i < s.size(); ++i) {
        const QChar c = s.at(i);
        if (!(c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-')))
            s[i] = QLatin1Char('_');
    }
    return QStringLiteral("gcslvl_") + s;
}

static QString panElementName(const QString &clipId)
{
    return QStringLiteral("gcspan_") + meterElementName(clipId).mid(7);
}

// Reads one of the "level" message's per-channel arrays (GValueArray of
// doubles, dBFS). Missing/short arrays fall back to the left value.
static bool readLevelArray(const GstStructure *s, const gchar *field, double &l, double &r)
{
    const GValue *v = gst_structure_get_value(s, field);
    if (!v) return false;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GValueArray *va = (GValueArray *) g_value_get_boxed(v);
    G_GNUC_END_IGNORE_DEPRECATIONS
    if (!va || va->n_values == 0) return false;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    l = g_value_get_double(g_value_array_get_nth(va, 0));
    r = (va->n_values > 1) ? g_value_get_double(g_value_array_get_nth(va, 1)) : l;
    G_GNUC_END_IGNORE_DEPRECATIONS
    return true;
}

// The project canvas the video track's restriction caps are built from
// (even-rounded size + frame-rate fraction). Shared by setClips()'s caps
// code and its "did the canvas change?" check so the two can never differ.
static CanvasSpec canvasOf(int width, int height, const QString &fpsStr, bool *fpsFromSettings)
{
    CanvasSpec c;
    c.width = width;
    c.height = height;
    if (c.width <= 0) c.width = 1920;
    if (c.height <= 0) c.height = 1080;
    // 4:2:0 video needs even dimensions; nothing more. (Rounding up to a
    // multiple of 16 was tested unnecessary for the preview, in both GL and
    // CPU mode, for the original and the proxy media, down to 1918x818.)
    // Profile sizes are validated even, so this only matters for odd values
    // coming from an old/hand-edited project.
    c.width = (c.width + 1) & ~1;
    c.height = (c.height + 1) & ~1;
    const bool parsed = FrameRate::parse(fpsStr, c.fpsN, c.fpsD);
    if (!parsed) { c.fpsN = 30; c.fpsD = 1; } // "auto"/unparsable: see TimelineEngine::canvasFor()
    if (fpsFromSettings) *fpsFromSettings = parsed;
    return c;
}
static CanvasSpec canvasFromSettings(bool *fpsFromSettings = nullptr)
{
    return canvasOf(ProjectSettings::value("project/width", 1920).toInt(), ProjectSettings::value("project/height", 1080).toInt(),
                    ProjectSettings::value("project/fps", "30").toString(), fpsFromSettings);
}

void TimelineEngine::setCanvas(int width, int height, const QString &fps)
{
    m_ownCanvas = canvasOf(width, height, fps, nullptr);
}

// The project canvas for this clip list: canvasFromSettings(), except that an
// unresolved "auto" (or unparsable) project frame rate is taken from the
// earliest video clip's discovered media (its asset is already resolved -
// setClips() only gets here after the asset gate) instead of a blanket 30 fps.
// QML normally resolves "auto" itself from the bin metadata once a video
// clip lands (TimelinePanel.maybeResolveAutoProfile()); this covers the
// cases where that could not happen (missing/odd metadata).
CanvasSpec TimelineEngine::canvasFor(const QVariantList &clips) const
{
    if (m_ownCanvas.width > 0) return m_ownCanvas;
    bool fpsKnown = false;
    CanvasSpec c = canvasFromSettings(&fpsKnown);
    if (fpsKnown) return c;
    double bestStart = 0;
    GESAsset *best = nullptr;
    for (const QVariant &v : clips) {
        const QVariantMap m = v.toMap();
        if (m.value("clipKind", "").toString() == QLatin1String("title")) continue;
        if (!m.value("hasVideo", true).toBool()) continue;
        QString path = m.value("itemPath").toString();
        if (path.startsWith("file://")) path = path.mid(7);
        GESAsset *a = m_assetCache.value(path, nullptr);
        if (!a || !GES_IS_URI_CLIP_ASSET(a)) continue;
        const double st = m.value("startTime").toDouble();
        if (!best || st < bestStart) { best = a; bestStart = st; }
    }
    if (!best) return c;
    GstDiscovererInfo *info = ges_uri_clip_asset_get_info(GES_URI_CLIP_ASSET(best));   // transfer none
    if (!info) return c;
    GList *vids = gst_discoverer_info_get_video_streams(info);                         // transfer full
    if (vids) {
        GstDiscovererVideoInfo *vi = GST_DISCOVERER_VIDEO_INFO(vids->data);
        const guint n = gst_discoverer_video_info_get_framerate_num(vi);
        const guint d = gst_discoverer_video_info_get_framerate_denom(vi);
        if (n > 0 && d > 0 && n <= 1000000 && d <= 1000000) { c.fpsN = int(n); c.fpsD = int(d); }
    }
    gst_discoverer_stream_info_list_free(vids);
    return c;
}

// The seek whose data the sinks hold right now: the seqnum of the segment on
// every sink, or GST_SEQNUM_INVALID while they are not on the same one.
static guint32 prerolledSeek(GstObject *pipeline)
{
    if (!GST_IS_PIPELINE(pipeline)) return GST_SEQNUM_INVALID;
    guint32 common = GST_SEQNUM_INVALID;
    bool same = true;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue v = G_VALUE_INIT;
    GstIteratorResult r;
    while (same && (r = gst_iterator_next(it, &v)) != GST_ITERATOR_DONE && r != GST_ITERATOR_ERROR) {
        if (r == GST_ITERATOR_RESYNC) {          // elements came or went: from the start
            gst_iterator_resync(it);
            common = GST_SEQNUM_INVALID;
            continue;
        }
        GstElement *e = GST_ELEMENT(g_value_get_object(&v));
        if (GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SINK) && !GST_IS_BIN(e)) {
            guint32 seq = GST_SEQNUM_INVALID;
            if (GstPad *pad = gst_element_get_static_pad(e, "sink")) {
                if (GstEvent *seg = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0)) {
                    seq = gst_event_get_seqnum(seg);
                    gst_event_unref(seg);
                }
                gst_object_unref(pad);
            }
            same = seq != GST_SEQNUM_INVALID && (common == GST_SEQNUM_INVALID || seq == common);
            common = seq;
        }
        g_value_reset(&v);
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return same ? common : GST_SEQNUM_INVALID;
}

// For the log: what each sink holds and in which state it is.
static QString sinkSeeks(GstElement *pipeline)
{
    QStringList out;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue v = G_VALUE_INIT;
    while (gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
        GstElement *e = GST_ELEMENT(g_value_get_object(&v));
        if (GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SINK) && !GST_IS_BIN(e)) {
            guint32 seq = GST_SEQNUM_INVALID;
            bool flushing = false;
            if (GstPad *pad = gst_element_get_static_pad(e, "sink")) {
                flushing = GST_PAD_IS_FLUSHING(pad);
                if (GstEvent *seg = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0)) {
                    seq = gst_event_get_seqnum(seg);
                    gst_event_unref(seg);
                }
                gst_object_unref(pad);
            }
            GstState cur = GST_STATE_NULL, pend = GST_STATE_VOID_PENDING;
            gst_element_get_state(e, &cur, &pend, 0);
            out << QString("%1 seek %2 %3>%4%5").arg(GST_OBJECT_NAME(e)).arg(seq)
                       .arg(gst_element_state_get_name(cur), gst_element_state_get_name(pend),
                            flushing ? " flushing" : "");
        }
        g_value_reset(&v);
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return out.join("; ");
}

// For the log: the pipeline and what is in it that has not finished a state change.
static QString unsettled(GstElement *pipeline)
{
    QStringList out;
    const auto look = [&out](GstElement *e) {
        GstState cur = GST_STATE_NULL, pend = GST_STATE_VOID_PENDING;
        const GstStateChangeReturn ret = gst_element_get_state(e, &cur, &pend, 0);
        if (ret == GST_STATE_CHANGE_SUCCESS || ret == GST_STATE_CHANGE_NO_PREROLL) return;
        out << QString("%1 %2 %3>%4").arg(GST_OBJECT_NAME(e), gst_element_state_change_return_get_name(ret),
                                          gst_element_state_get_name(cur), gst_element_state_get_name(pend));
    };
    look(pipeline);
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue v = G_VALUE_INIT;
    while (gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
        look(GST_ELEMENT(g_value_get_object(&v)));
        g_value_reset(&v);
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return out.isEmpty() ? QStringLiteral("everything settled") : "not settled: " + out.join("; ");
}

static GstBusSyncReply bus_sync_handler(GstBus *bus, GstMessage *message, gpointer user_data)
{
    Q_UNUSED(bus);
    TimelineEngine *engine = static_cast<TimelineEngine *>(user_data);

    // GStreamer gives ASYNC_DONE a number of its own; it gets the number of
    // the seek it belongs to here, while the sinks still hold that data.
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ASYNC_DONE) {
        const guint32 seq = prerolledSeek(GST_MESSAGE_SRC(message));
        if (seq != GST_SEQNUM_INVALID) gst_message_set_seqnum(message, seq);
    }

    if (GstContext *display = GlDisplay::fromSinkMessage(message)) engine->shareGlDisplay(display);

    if (gst_is_video_overlay_prepare_window_handle_message(message)) {
        GstVideoOverlay *overlay = GST_VIDEO_OVERLAY(GST_MESSAGE_SRC(message));

        // Confirmed by log timestamps: loading a saved project commits a
        // timeline full of clips immediately, and GES's preroll can ask
        // for a window handle before the QML VideoOutput has finished
        // creating its native window and reporting one back via
        // setWindowId(). Merely dropping this message without supplying a
        // handle does NOT stop the sink from creating its own fallback
        // top-level window - confirmed by testing; these X11 video sinks
        // only skip that if they actually receive a handle during this
        // synchronous callback. So actually wait here (on the GStreamer
        // streaming thread, not the Qt main thread - the main thread is
        // exactly what needs to run freely for setWindowId() to ever
        // arrive) for windowId to become available, up to a short bound in
        // case something is genuinely wrong, rather than ever letting the
        // sink proceed handle-less.
        // qml6glsink is not a GstVideoOverlay, so this message never fires
        // for it - but guard the busy-wait anyway rather than leave a
        // streaming-thread-blocking loop that could only ever time out on
        // that path.
        int waited_ms = 0;
        const int kStepMs = 5;
        const int kMaxWaitMs = 2000;
        while (!engine->isGLVideoSink() && engine->windowId() == 0 && waited_ms < kMaxWaitMs) {
            g_usleep(kStepMs * 1000);
            waited_ms += kStepMs;
        }

        if (engine->isGLVideoSink()) {
            qWarning() << "bus_sync_handler: prepare-window-handle arrived from"
                       << GST_OBJECT_NAME(GST_MESSAGE_SRC(message))
                       << "on the GL video path - a native video sink (stray window) was autoplugged "
                          "instead of qml6glsink; the pipeline was probably set to PAUSED before the sink was installed";
        }
        const qulonglong wid = engine->windowId();
        if (wid != 0) {
            gst_video_overlay_set_window_handle(overlay, wid);
        } else {
            qWarning() << "bus_sync_handler: windowId still 0 after" << kMaxWaitMs
                       << "ms wait - sink may fall back to its own window";
        }
        return GST_BUS_DROP;
    }
    return GST_BUS_PASS;
}

// --- GESSource keep-alive helpers (see m_retainedSources in the header) ---

// Weak-ref notify on retained sources: counts real disposals, so the test
// API can prove every released keep-alive ref was the last one.
static std::atomic<quint64> s_retainedDisposed{0};
static void onRetainedDisposed(gpointer, GObject *)
{
    s_retainedDisposed.fetch_add(1, std::memory_order_relaxed);
}

static bool elementIdle(GstElement *e)
{
    GST_OBJECT_LOCK(e);
    const bool idle = GST_STATE(e) == GST_STATE_NULL && GST_STATE_PENDING(e) == GST_STATE_VOID_PENDING;
    GST_OBJECT_UNLOCK(e);
    return idle;
}

// True once NLE has really removed this nleobject from its composition:
// no parent, reset by nle_object_reset() (stop == 0), and it plus every
// descendant are in NULL with nothing pending (pads deactivated, streaming
// threads joined). Only reads state - never changes anything.
static bool nleTreeIdle(GstElement *nle, QString *why)
{
    if (GstObject *parent = gst_object_get_parent(GST_OBJECT(nle))) {
        gst_object_unref(parent);
        if (why) *why = QStringLiteral("parent");
        return false;
    }
    guint64 stop = 0;
    g_object_get(nle, "stop", &stop, NULL);
    if (stop != 0) {
        if (why) *why = QStringLiteral("stop=%1").arg(stop);
        return false;
    }
    if (!elementIdle(nle)) {
        if (why) *why = QStringLiteral("state");
        return false;
    }
    if (GST_IS_BIN(nle)) {
        GstIterator *it = gst_bin_iterate_recurse(GST_BIN(nle));
        GValue item = G_VALUE_INIT;
        bool idle = true, done = false;
        QString childWhy;
        while (!done) {
            switch (gst_iterator_next(it, &item)) {
            case GST_ITERATOR_OK: {
                GstElement *child = GST_ELEMENT(g_value_get_object(&item));
                if (!elementIdle(child)) {
                    idle = false;
                    childWhy = QStringLiteral("child %1 state").arg(QString::fromUtf8(GST_OBJECT_NAME(child)));
                    done = true;
                }
                g_value_reset(&item);
                break;
            }
            case GST_ITERATOR_RESYNC:
                gst_iterator_resync(it);
                idle = true;
                childWhy.clear();
                break;
            case GST_ITERATOR_ERROR:
                idle = false;
                childWhy = QStringLiteral("iterator error");
                done = true;
                break;
            case GST_ITERATOR_DONE:
                done = true;
                break;
            }
        }
        g_value_unset(&item);
        gst_iterator_free(it);
        if (!idle) {
            if (why) *why = childWhy;
            return false;
        }
    }
    return true;
}

// TEST-ONLY fault injection (GCS_DEV_PADADDED_DELAY_MS /
// GCS_DEV_NOMOREPADS_DELAY_MS): an emission hook that sleeps on the
// streaming thread before a uridecodebin's pad-added / no-more-pads handlers
// run, to widen the GESSource use-after-free race window deterministically.
// Not installed at all unless one of the variables is set.
static gboolean devDelayHook(GSignalInvocationHint *ihint, guint nParams, const GValue *params, gpointer data)
{
    if (nParams < 1) return TRUE;
    GObject *inst = G_VALUE_HOLDS_OBJECT(&params[0]) ? static_cast<GObject *>(g_value_get_object(&params[0])) : nullptr;
    if (!inst || !GST_IS_ELEMENT(inst)) return TRUE;
    GstElementFactory *f = gst_element_get_factory(GST_ELEMENT(inst));
    if (!f || g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)), "uridecodebin") != 0) return TRUE;
    const int ms = GPOINTER_TO_INT(data);
    const char *sig = g_signal_name(ihint->signal_id);
    qWarning().noquote() << "DEVDELAY:" << sig << "on" << GST_OBJECT_NAME(inst) << "sleeping" << ms << "ms";
    g_usleep(gulong(ms) * 1000);
    qWarning().noquote() << "DEVDELAY:" << sig << "on" << GST_OBJECT_NAME(inst) << "resumed";
    return TRUE;
}

TimelineEngine::TimelineEngine(QObject *parent)
    : QObject(parent)
    , m_pipeline(nullptr)
    , m_timeline(nullptr)
    , m_windowId(0)
    , m_playing(false)
    , m_position(0)
    , m_totalDuration(0)
    , m_decoderPreference("nvidia")
    , m_nextSeek(-1)
    , m_commitWanted(false)
    , m_asyncTimeoutId(0)
    , m_wasEmpty(true)
    , m_commitPending(false)
    , m_commitedSignalId(0)
    , m_drAnchorPos(0)
    , m_drAnchorTimeMs(0)
    , m_drActive(false)
    , m_drLastPipelinePos(-1)
    , m_skipSmoothingTicks(0)
    , m_isSeeking(false)
{
    gst_init(nullptr, nullptr);
    ges_init();

    m_drClock.start();
    m_positionTimer = new QTimer(this);
    m_positionTimer->setInterval(10);  // Pitivi: DEFAULT_POSITION_LISTENING_INTERVAL = 10
    connect(m_positionTimer, &QTimer::timeout, this, &TimelineEngine::onPositionTimer);

    // Process-wide loader, shared with BackendManager's proxy installation (a
    // single thread, a single stuck-file handling).
    m_assetLoader = AssetLoader::shared();
    connect(m_assetLoader, &AssetLoader::resultReady, this, &TimelineEngine::onAssetLoaded);
    connect(m_assetLoader, &AssetLoader::cacheLockFreed, this, &TimelineEngine::resumeAssetWait);
    m_mediaStallTimer = new QTimer(this);
    m_mediaStallTimer->setInterval(1000);
    connect(m_mediaStallTimer, &QTimer::timeout, this, &TimelineEngine::checkMediaStall);
    // A proxy installation pass is loading files on the loader thread: watch it
    // for a stuck file exactly like the engine's own loads (stall dialog), and
    // once it ends replay the clip list that was parked behind it.
    connect(m_assetLoader, &AssetLoader::proxyPassStarted, this, [this]() {
        if (!m_mediaStallTimer->isActive()) m_mediaStallTimer->start();
    });
    connect(m_assetLoader, &AssetLoader::proxyPassEnded, this, [this](bool changed) {
        // Anything resolved before the installs/uninstalls took effect is stale.
        // Only the cache: m_assetFailures also holds files the user chose to skip.
        if (changed && m_hasAssetWaitClips) m_assetCache.clear();
        checkMediaStall();
        resumeAssetWait();
    });

    // Commit guard watchdog (see issueCommit()): ends a commit whose
    // "commited" never arrives (NLE drops it when a seek/EOS stack update
    // supersedes the commit's restart).
    m_commitWatchdog = new QTimer(this);
    m_commitWatchdog->setSingleShot(true);
    connect(m_commitWatchdog, &QTimer::timeout, this, &TimelineEngine::onCommitWatchdog);
    {
        // Testing / fault injection only: one timeout for both commit kinds.
        bool ok = false;
        const int ms = qEnvironmentVariableIntValue("GCS_COMMIT_WATCHDOG_MS", &ok);
        if (ok && ms > 0) {
            m_commitWatchdogLiveMs = m_commitWatchdogFullMs = ms;
            qWarning() << "TimelineEngine: GCS_COMMIT_WATCHDOG_MS =" << ms;
        }
        if (qEnvironmentVariableIntValue("GCS_LIVE_REFRESH_SEEK") == 1) {
            m_liveRefreshSeek = true;
            qWarning() << "TimelineEngine: GCS_LIVE_REFRESH_SEEK=1 - refresh seek after paused live commits";
        }
    }

    // GESSource keep-alive (see m_retainedSources in the header).
    if (qEnvironmentVariableIsSet("GCS_RETAIN_SOURCES") && qEnvironmentVariableIntValue("GCS_RETAIN_SOURCES") == 0) {
        m_retainSources = false;
        qWarning() << "TimelineEngine: GCS_RETAIN_SOURCES=0 - GESSource keep-alive DISABLED (A/B baseline only)";
    }
    m_retainDebug = qEnvironmentVariableIntValue("GCS_RETAIN_DEBUG") == 1;
    // TODO(remove-when-fixed-upstream): the keep-alive was verified against
    // GES 1.28.8. On a newer GES, remind (once per process) to run
    // tests/uaf_canary/uaf_canary.sh: the upstream bug may be fixed by now.
    {
        static bool s_gesVersionChecked = false;
        if (!s_gesVersionChecked) {
            s_gesVersionChecked = true;
            guint major = 0, minor = 0, micro = 0, nano = 0;
            ges_version(&major, &minor, &micro, &nano);
            constexpr guint kVerified = (1u << 16) | (28u << 8) | 8u;   // 1.28.8
            const guint running = (major << 16) | (minor << 8) | micro;
            if (running > kVerified) {
                qWarning().nospace() << "TimelineEngine: running GES " << major << '.' << minor << '.' << micro
                    << " is newer than 1.28.8, the version the GESSource keep-alive (GES use-after-free"
                       " workaround) was verified on - run tests/uaf_canary/uaf_canary.sh to check whether"
                       " it is still needed";
            }
        }
    }
    m_retainClock.start();
    m_retainSweepTimer = new QTimer(this);
    m_retainSweepTimer->setSingleShot(true);
    m_retainSweepTimer->setInterval(1000);
    connect(m_retainSweepTimer, &QTimer::timeout, this, [this]() { sweepRetainedSources("timer", false); });

    // TEST-ONLY fault injection, once per process (see devDelayHook()).
    {
        static bool s_devHooksInstalled = false;
        if (!s_devHooksInstalled) {
            s_devHooksInstalled = true;
            const int padMs = qEnvironmentVariableIntValue("GCS_DEV_PADADDED_DELAY_MS");
            const int nmpMs = qEnvironmentVariableIntValue("GCS_DEV_NOMOREPADS_DELAY_MS");
            if (padMs > 0) {
                g_signal_add_emission_hook(g_signal_lookup("pad-added", GST_TYPE_ELEMENT), 0,
                                           devDelayHook, GINT_TO_POINTER(padMs), nullptr);
                qWarning() << "TimelineEngine: TEST-ONLY GCS_DEV_PADADDED_DELAY_MS =" << padMs;
            }
            if (nmpMs > 0) {
                g_signal_add_emission_hook(g_signal_lookup("no-more-pads", GST_TYPE_ELEMENT), 0,
                                           devDelayHook, GINT_TO_POINTER(nmpMs), nullptr);
                qWarning() << "TimelineEngine: TEST-ONLY GCS_DEV_NOMOREPADS_DELAY_MS =" << nmpMs;
            }
        }
    }

    // Last-picture hold (holdFrame()): a safety timeout, and the short delay
    // between "rebuild settled" and the release (the sink's new buffer is
    // handed to the video item through a queued update; releasing a moment
    // later guarantees it is drawn before the held picture goes).
    m_holdTimeout = new QTimer(this);
    m_holdTimeout->setSingleShot(true);
    m_holdTimeout->setInterval(5000);
    connect(m_holdTimeout, &QTimer::timeout, this, [this]() { releaseHeldFrame("timeout"); });
    m_holdRelease = new QTimer(this);
    m_holdRelease->setSingleShot(true);
    m_holdRelease->setInterval(60);
    connect(m_holdRelease, &QTimer::timeout, this, [this]() {
        if (m_frameHeld && previewSettled() && m_nextSeek < 0 && !m_commitWanted)
            releaseHeldFrame("settled");
    });

    m_pendingClipsTimer = new QTimer(this);
    m_pendingClipsTimer->setSingleShot(true);
    m_pendingClipsTimer->setInterval(3000);
    connect(m_pendingClipsTimer, &QTimer::timeout, this, [this]() {
        if (!m_hasPendingClips) return;
        // Still mid-flight: applying now would reintroduce exactly the
        // use-after-free this deferral exists to prevent (teardown while a
        // decodebin is still prerolling). Wait another round instead - this
        // cannot postpone forever, because every async operation is backed
        // by addAsyncTimeout()'s own watchdog, and asyncTimeoutCallback()
        // applies the pending clip list itself once it fires.
        if (isBusyAsync()) {
            qWarning() << "setClips: deferred clip list still waiting - pipeline async op "
                          "in flight, retrying later";
            m_pendingClipsTimer->start();
            return;
        }
        // A commit is still in flight: the replayed rebuild must not overlap
        // it. The commit watchdog always ends this state.
        if (m_commitInFlight) {
            qDebug() << "setClips: deferred clip list waiting for commit #" << m_commitsIssued;
            m_pendingClipsTimer->start();
            return;
        }
        // The pipeline being PLAYING is a normal, possibly long-lived state
        // (the user watching a clip), NOT a stuck operation - unlike the
        // commit-confirmation-never-arrived case below, there is no
        // watchdog that will ever force this to resolve on its own, so
        // this branch must keep deferring indefinitely rather than ever
        // force-applying. Confirmed live (2026-11-04): a reload that forced
        // its way through while the pipeline was actively PLAYING crashed
        // with a SIGSEGV deep inside libges/libgstreamer - this 3s retry
        // existing at all must never become a backdoor around that.
        GstState state = GST_STATE_NULL, pending = GST_STATE_VOID_PENDING;
        if (m_pipeline) gst_element_get_state(GST_ELEMENT(m_pipeline), &state, &pending, 0);
        if (state == GST_STATE_PLAYING || pending == GST_STATE_PLAYING || m_playing) {
            qDebug() << "setClips: deferred clip list still waiting - pipeline is playing, "
                        "retrying later";
            m_pendingClipsTimer->start();
            return;
        }
        qWarning() << "setClips: commit confirmation never arrived - applying "
                      "deferred clip list anyway to keep engine and UI in sync";
        // The commit may in fact still be running on a streaming thread (a
        // slow disk can take longer than this timer): take the pipeline to
        // READY first so no streaming thread is inside the clips the
        // replayed list is about to tear down.
        if (m_commitPending) quiesceToReady("forced replay after missing commit confirmation");
        m_commitPending = false;
        applyPendingClips();
        endRebuildIfIdle();
    });

    m_scrub = std::make_unique<ScrubAudio>();
    m_nestedPreview = NestedSource::newPreview();
    createPipeline();
}

TimelineEngine::~TimelineEngine()
{
    releaseHeldFrame("engine destroyed");
    if (m_frameWatchProbe) setFrameWatch(false);
    destroyPipeline();
    m_scrub->shutdown();
}

qulonglong TimelineEngine::windowId() const {
    return m_windowId;
}

void TimelineEngine::shareGlDisplay(GstContext *context) {
    // The sink says this inside its own state change; the bins are walked later.
    QMetaObject::invokeMethod(this, [this, context]() {
        if (m_pipeline) gst_element_set_context(GST_ELEMENT(m_pipeline), context);
        gst_context_unref(context);
    }, Qt::QueuedConnection);
}

bool TimelineEngine::isGLVideoSink() const {
    return Qml6GLSink::enabled();
}

bool TimelineEngine::videoOutputReady() const {
    return isGLVideoSink() ? m_glSinkInstalled : (m_windowId != 0);
}

void TimelineEngine::createPipeline()
{
    if (m_pipeline) return;

    m_pipeline = ges_pipeline_new();
    // GES reads GES_GL_MODE when the video track is created, so it has to be
    // set before the timeline exists. Only worth it when the GL sink path is
    // in use (the native-window sink cannot take GLMemory).
    // With "cpu" chosen nothing may use the GPU: the CPU timeline then.
    const bool gl = Qml6GLSink::enabled() && GlTimeline::enabled() && m_decoderPreference != QLatin1String("cpu");
    if (gl != m_glMode) {
        m_glMode = gl;
        emit glModeChanged();
    }
    GlTimeline::setGesGlMode(m_glMode);
    qDebug() << "TimelineEngine: GL timeline mode" << (m_glMode ? "ON" : "off");
    m_timeline = ges_timeline_new_audio_video();
    SeekFrame::install(GST_ELEMENT(m_timeline));

    ges_pipeline_set_mode(m_pipeline, GES_PIPELINE_MODE_PREVIEW);
    g_signal_connect(m_pipeline, "deep-element-added", G_CALLBACK(onDeepElementAdded), this);

    // Auto-transition bekapcsolása a TIMELINE szinten (mint Pitivi-ben)
    g_object_set(m_timeline, "auto-transition", TRUE, NULL);

    // Mixing engedélyezése minden track-on (audio crossfade-hez szükséges)
    GList *tracks = ges_timeline_get_tracks(m_timeline);
    for (GList *tmp = tracks; tmp; tmp = tmp->next) {
        GESTrack *track = GES_TRACK(tmp->data);
        g_object_set(track, "mixing", TRUE, NULL);
        qDebug() << "Track mixing enabled for track type:" << track->type;
    }
    g_list_free_full(tracks, gst_object_unref);

    // A rebuilt pipeline keeps the preview scale the combo box shows.
    if (m_previewScale > 1) applyEarlyPreviewScale();

    // Layereket a setClips() hozza létre dinamikusan a trackId-k alapján.
    // Alapértelmezett V1, V2, A1, A2 layerek, ha nincs még klip.
    ensureLayers({"V2", "V1", "A1", "A2"});

    if (!ges_pipeline_set_timeline(m_pipeline, m_timeline)) {
        qCritical() << "createPipeline: ges_pipeline_set_timeline failed";
        emit error("Failed to attach timeline to pipeline");
    }

    GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(m_pipeline));
    gst_bus_set_sync_handler(bus, bus_sync_handler, this, NULL);
    gst_bus_add_watch(bus, busCallback, this);
    gst_object_unref(bus);

    // Preview-only master audio chain: volume (master fader) + level (master
    // meter), installed through playbin's "audio-filter" property. The bin is
    // passed WITHOUT an extra unref after g_object_set - exactly like the
    // "video-filter" install in setPreviewScale() (see the long comment
    // there: an added unref caused a use-after-free because playbin owns it).
    {
        GError *ferr = nullptr;
        GstElement *afilter = gst_parse_bin_from_description(
            "volume name=gcsmastervol ! level name=gcsmaster interval=50000000 post-messages=true",
            TRUE, &ferr);
        if (afilter) {
            GstElement *mv = gst_bin_get_by_name(GST_BIN(afilter), "gcsmastervol");   // new ref
            if (mv) { g_object_set(mv, "volume", m_masterVolume, nullptr); gst_object_unref(mv); }
            // Never let GAP-flagged buffers reach the audio sink. While no
            // audio source is audible at the playhead the mixer outputs
            // GAP-only data (an empty audio row, a hole, only muted
            // sources); when real audio then starts, the sink's position
            // jumps to the end of the clip and the playhead races through
            // the next clips and stalls. Measured with the sink alone -
            // independent of our effects and of this filter's elements.
            // The buffers carry silence, so only the flag is cleared.
            if (GstElement *lv = gst_bin_get_by_name(GST_BIN(afilter), "gcsmaster")) {
                GstPad *sp = gst_element_get_static_pad(lv, "src");
                if (sp) {
                    gst_pad_add_probe(sp, GST_PAD_PROBE_TYPE_BUFFER,
                        [](GstPad *, GstPadProbeInfo *info, gpointer) -> GstPadProbeReturn {
                            GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
                            if (b && GST_BUFFER_FLAG_IS_SET(b, GST_BUFFER_FLAG_GAP)) {
                                b = gst_buffer_make_writable(b);
                                GST_BUFFER_FLAG_UNSET(b, GST_BUFFER_FLAG_GAP);
                                GST_PAD_PROBE_INFO_DATA(info) = b;
                            }
                            return GST_PAD_PROBE_OK;
                        }, nullptr, nullptr);
                    gst_object_unref(sp);
                }
                // Audio scrub tap: its own probe on the same pad, added AFTER
                // the GAP-clearing one above (probes run in insertion order).
                // ScrubAudio keeps its own pad ref; destroyPipeline() detaches
                // it before the pipeline goes away.
                if (m_scrub) m_scrub->attach(lv);
                gst_object_unref(lv);
            }
            g_object_set(m_pipeline, "audio-filter", afilter, nullptr);
        } else {
            qWarning() << "createPipeline: audio filter failed:" << (ferr ? ferr->message : "?");
        }
        if (ferr) g_error_free(ferr);
    }

    gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_NULL);

    // qml6glsink spike: re-install the GL sink on every rebuild (decoder
    // preference change, etc.) exactly the way m_windowId is retained and
    // re-embedded for the native-window path - see setDecoderPreference()'s
    // comment on m_windowId. If the GL item doesn't exist yet (app still
    // starting up), this is a no-op; setGLVideoItem() installs it once the
    // item becomes ready, and videoOutputReady() keeps the pipeline parked
    // at NULL/dormant until then.
    if (isGLVideoSink() && m_glVideoItem) {
        installGLSink();
    }
}

void TimelineEngine::destroyPipeline()
{
    // Pitivi pattern: töröljük az async timeout-ot
    removeAsyncTimeout();
    drInvalidate();
    m_restoreAfterQuiesce = false;
    m_awaitingPreroll = false;
    stopPrerollWatchdog();

    // Lecsatlakozás a "commited" signal-ról
    if (m_timeline && m_commitedSignalId != 0) {
        g_signal_handler_disconnect(m_timeline, m_commitedSignalId);
        m_commitedSignalId = 0;
    }

    // The scrub probe sits inside the pipeline's audio-filter bin: remove it
    // and stop the side pipeline before the pipeline is torn down.
    if (m_scrub) { m_scrub->detach(); m_scrub->shutdown(); }

    if (m_pipeline) {
        g_signal_handlers_disconnect_by_data(m_pipeline, this);
        // Bus watch és sync handler eltávolítása ELŐBB, különben
        // a GSource referenciát tart a GLib main context-ben
        // és megakadályozza a clean exit-et.
        GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(m_pipeline));
        if (bus) {
            gst_bus_remove_watch(bus);
            gst_bus_set_sync_handler(bus, NULL, NULL, NULL);
            gst_object_unref(bus);
        }
        gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_NULL);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
    }
    // The pipeline (and every streaming thread in it) is gone: nothing can
    // call into a retained GESSource any more.
    sweepRetainedSources("destroyPipeline", true);
    if (m_retainSweepTimer) m_retainSweepTimer->stop();
    // installGLSink() keeps its own sunk ref in m_glSinkBin (playsink only
    // took an extra one), so the pipeline's teardown above does NOT free
    // the sink bin: measured live, the bin is still alive with refcount 1
    // (ours) after the pipeline has been finalized. Drop it here, or every
    // rebuild (setDecoderPreference()) leaks a whole qml6glsink bin.
    // clearGLVideoItem() already unref'd and nulled it if it ran first.
    // m_glSinkElement is a borrowed pointer into that bin. m_glVideoItem is
    // retained, same rationale as m_windowId above: the next
    // createPipeline() re-installs a fresh sink bin against the same QML
    // item.
    if (m_glSinkBin) {
        gst_object_unref(m_glSinkBin);
        m_glSinkBin = nullptr;
    }
    m_glSinkElement = nullptr;
    m_timelineGradeEl = nullptr;
    m_glSinkInstalled = false;
    m_timeline = nullptr;
    m_layers.clear();
    m_commitPending = false;
    m_commitWanted = false;
    m_commitInFlight = false;
    if (m_commitWatchdog) m_commitWatchdog->stop();
    m_refreshSeekAfterCommit = false;
    m_nextSeek = -1;
    m_nextSeekScrub = false;
    m_wasEmpty = true;
    // A pending decoder-rebuild "resume playback once the rebuild commits"
    // intent is meaningless once the pipeline it was waiting on is gone -
    // without this it could survive into a later, unrelated edit and fire
    // play() out of nowhere.
    m_resumePlayAfterDecoderChange = false;
    m_resumePlayAfterRescale = false;
    m_playRequestedAfterCommit = false;

    // A snapshot taken against the OLD pipeline must never be replayed into
    // a new one. setDecoderPreference() emits decoderPreferenceApplied(),
    // and QML responds by calling updateTimelineEngine() with the current
    // model anyway, so nothing is lost by discarding it here.
    m_hasPendingClips = false;
    m_pendingClips.clear();
    if (m_pendingClipsTimer) m_pendingClipsTimer->stop();

    // The old pipeline's GES clips are gone - a clip list identical to the
    // last one applied is no longer actually reflected in any live object,
    // so the no-op short-circuit below must not skip the next real rebuild.
    m_hasAppliedClips = false;
    m_lastAppliedClips.clear();

    // Every cached GESClip* below belonged to the pipeline just torn down -
    // the pointers are already dangling, so drop them rather than carry
    // them into whatever pipeline createPipeline() builds next.
    m_clipObjects.clear();
    m_appliedClips.clear();
}

// Extracted verbatim from setClips()'s former inline add loop (Stage 4/5
// prep, Step 3) so the add-only fast path below can place a single clip
// using the exact same logic as a full rebuild, instead of a second,
// divergence-prone copy.
void TimelineEngine::addPanEffect(GESClip *clip, const QString &clipId)
{
    if (!clip || clipId.isEmpty()) return;

    const QByteArray desc = "audiopanorama name=" + panElementName(clipId).toUtf8()
                            + " method=simple";
    GESEffect *fx = ges_effect_new(desc.constData());   // floating ref
    if (!fx) {
        qWarning() << "addPanEffect: ges_effect_new failed for" << clipId;
        return;
    }
    ges_meta_container_set_boolean(GES_META_CONTAINER(fx), kPanMetaKey, TRUE);

    // Same index rule as the meter: 0 = last link of the chain. The pan is
    // added BEFORE the meter, so the meter (also inserted at 0 afterwards)
    // ends up after the pan and measures the panned signal.
    GError *err = nullptr;
    if (!ges_clip_add_top_effect(clip, GES_BASE_EFFECT(fx), 0, &err)) {
        qWarning() << "addPanEffect: ges_clip_add_top_effect failed for" << clipId
                   << ":" << (err ? err->message : "unknown error");
        if (err) g_error_free(err);
        // fx is already finalized by GES here - see addMeterEffect().
        return;
    }
    // INTENTIONALLY NOT UNREFFED (add_top_effect sinks the floating ref).
}

void TimelineEngine::addMeterEffect(GESClip *clip, const QString &clipId)
{
    if (!clip || clipId.isEmpty()) return;

    const QString name = meterElementName(clipId);
    const QByteArray desc = "level name=" + name.toUtf8()
                            + " interval=50000000 post-messages=true";
    GESEffect *fx = ges_effect_new(desc.constData());   // floating ref
    if (!fx) {
        qWarning() << "addMeterEffect: ges_effect_new failed for" << clipId;
        return;
    }
    ges_meta_container_set_boolean(GES_META_CONTAINER(fx), kMeterMetaKey, TRUE);

    // Index 0 = the LAST link of the effect chain (measured: an effect at
    // index 0 sees the output of the effects at higher indices; adding
    // there matches ClipEffects::applyToClip()'s ordering rule), i.e. the
    // meter sees the signal after every user effect on the clip.
    GError *err = nullptr;
    if (!ges_clip_add_top_effect(clip, GES_BASE_EFFECT(fx), 0, &err)) {
        qWarning() << "addMeterEffect: ges_clip_add_top_effect failed for" << clipId
                   << ":" << (err ? err->message : "unknown error");
        if (err) g_error_free(err);
        // Do NOT touch fx: ges_container_add() ref_sinks it and unrefs it
        // again on failure, so it is already finalized (verified live on
        // GES 1.28.8 - the former ref_sink+unref cleanup here hit freed
        // memory: "g_object_ref_sink: assertion 'G_IS_OBJECT' failed" for
        // a clip whose file has no audio stream).
        return;
    }
    // INTENTIONALLY NOT UNREFFED: ges_clip_add_top_effect() sinks the
    // floating ref (same ownership pattern as ClipEffects::applyToClip()).
}

// The wipe shape this clip asks GesTransitions::applyTransitionTypes() to
// put on the GES auto-transition at its end - empty means "leave GES's
// default crossfade alone". Same filter as the pending-list builder in
// setClips(). Recorded in m_appliedClips so the incremental fast path can
// see a transition-type change: that path never re-runs
// applyTransitionTypes(), so such a change must take the full rebuild.
static QString wipeNickFor(const QVariantMap &clipMap)
{
    if (!clipMap.value("hasTransition", false).toBool()) return QString();
    const QString type = clipMap.value("transitionType").toString();
    if (type == QLatin1String("crossfade") || type == QLatin1String("dissolve")) return QString();
    return type;
}

// The softness/direction ("border"/"invert") a wipe clip asks for, as one
// comparable string; kept next to wipeNick in m_appliedClips so a change that
// the live path (tryApplyLiveTransitionChanges) did not take is not silently
// ignored by the incremental fast path.
static QString wipeParamsFor(const QVariantMap &clipMap)
{
    if (!clipMap.value("hasTransition", false).toBool()) return QString();
    return QString::number(qMax(0, clipMap.value("transitionBorder", 0).toInt())) + QLatin1Char(':')
           + (clipMap.value("transitionInvert", false).toBool() ? QLatin1Char('1') : QLatin1Char('0'));
}

void TimelineEngine::addNestedClip(const TimelineClip &c, const QVariantMap &clipMap, qint64 &maxDuration)
{
    GESLayer *layer = m_layers.value(c.trackId, nullptr);
    GESTrackType type;
    if (!layer || c.durationSeconds <= 0 || !ClipBuilder::trackTypeOf(c, &type)) return;
    NestedSource::Context ctx;
    ctx.width = m_nestedCanvas.width;
    ctx.height = m_nestedCanvas.height;
    ctx.fpsNum = m_nestedCanvas.fpsN;
    ctx.fpsDen = m_nestedCanvas.fpsD;
    ctx.gl = m_glMode;
    ctx.projectDir = m_projectDir;
    ctx.preview = m_nestedPreview;
    ctx.asset = [this](const QString &path) { return m_assetCache.value(path, nullptr); };
    GESClip *added = NestedSource::addClip(layer, c, type, ctx);
    if (!added) {
        qWarning() << "TimelineEngine: nested timeline clip refused:" << c.clipId;
        emit error("Could not place timeline clip");
        return;
    }
    const qint64 endMs = (c.startTime + c.durationSeconds) * 1000;
    if (endMs > maxDuration) maxDuration = endMs;
    if (c.clipId.isEmpty()) return;
    m_clipObjects.insert(c.clipId, added);
    QVariantMap applied;
    applied["itemPath"] = ClipBuilder::localPath(c.itemPath);
    applied["trackId"] = c.trackId;
    applied["startTime"] = c.startTime;
    applied["durationSeconds"] = c.durationSeconds;
    applied["sourceOffset"] = c.sourceOffset;
    applied["speed"] = c.speed;
    applied["hasVideo"] = c.hasVideo;
    applied["hasAudio"] = c.hasAudio;
    applied["effects"] = c.effects;
    applied["clipKind"] = c.clipKind;
    applied["nestedClips"] = c.nestedClips;
    applied["wipeNick"] = wipeNickFor(clipMap);
    applied["wipeParams"] = wipeParamsFor(clipMap);
    m_appliedClips.insert(c.clipId, applied);
    ClipEffects::applyToClip(added, c.effects, m_projectDir, m_glMode, ClipEffects::DisabledEffects::AddInactive);
    CutLayer::addTap(added, c);
    if (c.hasAudio) {
        if (!qEnvironmentVariableIsSet("GCS_DISABLE_PAN")) addPanEffect(added, c.clipId);
        if (!qEnvironmentVariableIsSet("GCS_DISABLE_METER")) addMeterEffect(added, c.clipId);
    }
}

// How much media a clip of this length shows (up to the next nanosecond).
static GstClockTime mediaLength(GstClockTime duration, double speed)
{
    return speed == 1.0 ? duration : GstClockTime(std::ceil(double(duration) * speed));
}

void TimelineEngine::addClipToGES(const QVariantMap &clipMap, qint64 &maxDuration)
{
    const ClipBuilder::Clip c = ClipBuilder::fromMap(clipMap);
    const QString &clipId = c.clipId;
    const QString path = ClipBuilder::localPath(c.itemPath);
    const QString &trackId = c.trackId;
    const double start = c.startTime;
    double duration = c.durationSeconds;
    const double inPoint = c.sourceOffset;
    const bool hasVideo = c.hasVideo;
    const bool hasAudio = c.hasAudio;

    // TITLE CLIPS - no source file at all, so this branch MUST come
    // before the media lookup below (which would otherwise reject every
    // title as "missing media").
    if (c.isTitle()) {
        GESLayer *titleLayer = m_layers.value(trackId, nullptr);
        if (!titleLayer) {
            qWarning() << "TimelineEngine: unknown trackId for title clip:" << trackId;
            return;
        }
        if (duration <= 0) return;

        QString titleErr;
        GESAsset *titleAsset = ClipBuilder::titleAsset(&titleErr);
        if (!titleAsset) {
            qWarning() << "TimelineEngine: could not request title asset:" << titleErr;
            emit error("Could not create title clip");
            return;
        }

        GESClip *titleClip = ClipBuilder::addTitle(titleLayer, titleAsset, c);
        if (!titleClip) {
            qWarning() << "TimelineEngine: layer refused title clip placement on" << trackId;
            emit error("Could not place title clip");
            return;
        }

        qint64 titleEndMs = (start + duration) * 1000;
        if (titleEndMs > maxDuration) maxDuration = titleEndMs;

        if (!clipId.isEmpty()) {
            m_clipObjects.insert(clipId, titleClip);
            QVariantMap appliedFields;
            appliedFields["itemPath"] = QString();
            appliedFields["trackId"] = trackId;
            appliedFields["startTime"] = start;
            appliedFields["durationSeconds"] = duration;
            appliedFields["sourceOffset"] = 0.0;
            // The input flags (same defaults as below), so setClips()'s
            // fast-path diff compares like with like; a title itself is
            // always video-only regardless.
            appliedFields["hasVideo"] = hasVideo;
            appliedFields["hasAudio"] = hasAudio;
            appliedFields["effects"] = c.effects;
            appliedFields["clipKind"] = c.clipKind;
            appliedFields["titleParams"] = c.titleParams;
            appliedFields["wipeNick"] = wipeNickFor(clipMap);
            appliedFields["wipeParams"] = wipeParamsFor(clipMap);
            m_appliedClips.insert(clipId, appliedFields);
        }
        ClipEffects::applyToClip(titleClip, ClipBuilder::titleEffects(c.effects), m_projectDir, m_glMode, ClipEffects::DisabledEffects::AddInactive);
        return;
    }

    // What a Track Between node cuts out of another clip.
    if (c.isCut()) {
        GESLayer *layer = m_layers.value(trackId, nullptr);
        GESClip *added = layer && duration > 0 ? CutLayer::addClip(layer, c) : nullptr;
        if (!added) {
            qWarning() << "TimelineEngine: layer refused" << clipId << "on" << trackId;
            return;
        }
        m_clipObjects.insert(clipId, added);
        QVariantMap applied{{"itemPath", QString()}, {"trackId", trackId}, {"startTime", start}, {"durationSeconds", duration}, {"sourceOffset", 0.0},
                            {"hasVideo", hasVideo}, {"hasAudio", hasAudio}, {"effects", QString()}, {"clipKind", c.clipKind},
                            {"wipeNick", wipeNickFor(clipMap)}, {"wipeParams", wipeParamsFor(clipMap)}};
        m_appliedClips.insert(clipId, applied);
        return;
    }

    // Another timeline as one clip.
    if (c.isNested()) {
        addNestedClip(c, clipMap, maxDuration);
        return;
    }

    // The asset must already have been resolved off the main thread by
    // the AssetLoader (setClips()'s gate guarantees that); this function
    // NEVER runs discovery itself - it can hang on an unresponsive disk.
    QFileInfo fi(path);   // only used for fileName() (no I/O)
    GESAsset *asset = m_assetCache.value(path, nullptr);
    if (!asset) {
        const auto failure = m_assetFailures.constFind(path);
        if (failure == m_assetFailures.constEnd()) {
            // Not expected: e.g. reloadAssets() cleared the cache mid-call.
            qWarning() << "TimelineEngine: asset not resolved yet, skipping clip:" << path;
            return;
        }
        if (failure->missing) {
            qWarning() << "TimelineEngine: File missing, skipping clip:" << path;
            emit error("Missing file: " + fi.fileName());
        } else {
            qWarning() << "TimelineEngine: media could not be read, skipping clip:" << path
                       << failure->error;
            emit error("Media could not be read: " + fi.fileName());
        }
        if (!clipId.isEmpty()) emit clipMediaMissing(clipId);
        return; // Kihagyjuk ezt a klipet, hogy ne omoljon össze a GES
    }

    // Megfelelő layer kiválasztása trackId alapján
    GESLayer *targetLayer = m_layers.value(trackId, nullptr);
    if (!targetLayer) {
        qWarning() << "Unknown trackId:" << trackId << "- skipping clip";
        return;
    }

    GESTrackType trackType;
    if (!ClipBuilder::trackTypeOf(c, &trackType)) return;

    // m_assetCache (filled by the AssetLoader results) is keyed by file
    // path; the returned asset pointer is never released (see the
    // INTENTIONALLY NOT UNREFFED comment below).
    GError *err = NULL;

    if (asset && !err) {
        // Keep the originally requested duration; don't pre-clamp here.
        // GstDiscoverer can slightly under-report a source's real duration
        // for some proxy files (e.g. certain MPEG-PS proxies), which used
        // to cause this function to silently shrink a clip that actually
        // requests its source's full length - visibly correct next to it
        // (still starting where it should), but ending early and leaving
        // a gap before the following clip. GES itself will still clamp
        // the add below if the shortfall is real; the recovery step after
        // ges_layer_add_asset() handles small, spurious shortfalls.
        //
        // A fixed safety-margin clamp was tried here (see TODO.txt,
        // "FIXED (partial, with a known tradeoff)") to dodge a
        // mpegpsdemux seek-accuracy dead zone near some clips' tails -
        // rejected: the margin needed varies per file/pipeline (measured
        // up to ~880ms in the full GES pipeline, wider than any one fixed
        // guess), it still reintroduces a visible gap Kdenlive doesn't
        // have, and it only band-aids this one proxy format rather than
        // actually making seeking safe in general. The real mitigation
        // for that dead zone now lives in seek() (clamp the SEEK TARGET
        // to one frame before the true end, never the clip's placed
        // duration) and the async watchdog (bounded, self-recovering).
        double requestedDuration = duration;

        if (duration > 0) {
            qDebug() << "Adding clip:" << path << "trackId:" << trackId << "start:" << start
                     << "duration:" << duration << "inPoint:" << inPoint << "hasTransition:" << c.hasTransition
                     << "transitionDuration:" << c.transitionDuration << "transitionType:" << c.transitionType;

            const TimeConv::Span clipSpan = TimeConv::span(start, duration);
            GESClip *addedClip = ClipBuilder::addMedia(targetLayer, asset, c, trackType);

            if (!addedClip) {
                // The layer refused the placement (e.g. a conflicting
                // clip already there) - without checking this, the
                // clip stays visible in the QML model but never
                // actually plays, with no feedback to the user.
                qWarning() << "TimelineEngine: layer refused clip placement:" << path;
                emit error("Could not place clip: " + fi.fileName());
            } else {
                // GES may have clamped the clip shorter than requested
                // (e.g. the asset's discovered duration coming in a
                // touch short of what was asked for). For small
                // shortfalls, try to recover the full requested
                // duration by raising max-duration and re-asserting it -
                // verified empirically to succeed for the sub-second
                // GstDiscoverer under-reporting case this guards
                // against. Only fall back to visibly shrinking the
                // clip (and telling QML about it) if that recovery
                // doesn't work or the shortfall is too large to be
                // this kind of rounding/metadata noise.
                GstClockTime actualDuration = ges_timeline_element_get_duration(GES_TIMELINE_ELEMENT(addedClip));
                double actualDurationSec = (double)actualDuration / GST_SECOND;
                double shortfall = requestedDuration - actualDurationSec;
                if (shortfall > 0.001) {
                    if (shortfall <= 0.5) {
                        GstClockTime reqEnd = TimeConv::secToNs(inPoint) + mediaLength(clipSpan.duration, c.speed);
                        ges_timeline_element_set_max_duration(GES_TIMELINE_ELEMENT(addedClip), reqEnd);
                        ges_timeline_element_set_duration(GES_TIMELINE_ELEMENT(addedClip), clipSpan.duration);
                        actualDuration = ges_timeline_element_get_duration(GES_TIMELINE_ELEMENT(addedClip));
                        actualDurationSec = (double)actualDuration / GST_SECOND;
                        shortfall = requestedDuration - actualDurationSec;
                    }
                    if (shortfall > 0.001 && !clipId.isEmpty()) {
                        emit clipDurationClamped(clipId, actualDurationSec);
                    }
                }
                duration = actualDurationSec;

                qint64 endMs = (start + duration) * 1000;
                if (endMs > maxDuration) maxDuration = endMs;

                // Record what actually landed in GES - deliberately
                // AFTER the success check above, so a skipped/refused
                // clip (missing file, unknown track, no A/V, placement
                // refused) is never recorded as "applied" (see the
                // m_appliedClips declaration comment in the header for
                // why that distinction matters for a future diff).
                // Borrowed pointer only - see m_clipObjects' comment.
                if (!clipId.isEmpty()) {
                    m_clipObjects.insert(clipId, addedClip);
                    QVariantMap appliedFields;
                    appliedFields["itemPath"] = path;
                    appliedFields["trackId"] = trackId;
                    appliedFields["startTime"] = start;
                    appliedFields["durationSeconds"] = duration;
                    appliedFields["sourceOffset"] = inPoint;
                    appliedFields["speed"] = c.speed;
                    appliedFields["hasVideo"] = hasVideo;
                    appliedFields["hasAudio"] = hasAudio;
                    const QString &effectsJson = c.effects;
                    appliedFields["effects"] = effectsJson;
                    appliedFields["wipeNick"] = wipeNickFor(clipMap);
                    appliedFields["wipeParams"] = wipeParamsFor(clipMap);
                    m_appliedClips.insert(clipId, appliedFields);

                    // Effects are applied to the just-created GESClip, not
                    // before it exists - ClipEffects::applyToClip() looks
                    // up track elements via ges_clip_find_track_element(),
                    // which needs the clip to already be sitting in a
                    // layer belonging to a timeline.
                    ClipEffects::applyToClip(addedClip, effectsJson, m_projectDir, m_glMode,
                                             ClipEffects::DisabledEffects::AddInactive);
                    CutLayer::addTap(addedClip, c);
                    if (!m_nodeThumbClip.isEmpty() && clipId == m_nodeThumbClip)
                        ClipEffects::setGradeNodeThumbs(addedClip, true, m_nodeThumbWidth);
                    if (!m_probeClip.isEmpty() && clipId == m_probeClip)
                        ClipEffects::setGradeProbe(addedClip, m_probeNode, m_probeWidth);

                    // Stage C2/C3: hidden per-track metering and panning.
                    // Pan is added first (so the meter measures its output);
                    // both are added AFTER the user's effects. Video-only
                    // rows and title clips get none.
                    if (hasAudio) {
                        if (!qEnvironmentVariableIsSet("GCS_DISABLE_PAN"))
                            addPanEffect(addedClip, clipId);
                        if (!qEnvironmentVariableIsSet("GCS_DISABLE_METER"))
                            addMeterEffect(addedClip, clipId);
                    }
                }
            }

            // AUTO-TRANSITION: A klipek átfedése miatt automatikusan létrejön a transition
        }

        // INTENTIONALLY NOT UNREFFED. The asset request (now
        // ges_asset_request_finish() on the AssetLoader thread, previously
        // ges_uri_clip_asset_request_sync()) is transfer-full, so this
        // leaks one GESAsset reference per DISTINCT SOURCE FILE (bounded
        // by m_assetCache above, which holds one reference per path -
        // previously this leaked once per clip on every drag/drop/split/delete/
        // decoder-rebuild, now it leaks once per path, ever).
        // An earlier attempt to fix that leak here (first with
        // gst_object_unref(), then "corrected" to g_object_unref())
        // was reverted after two separate live crashes on this same
        // day while testing other, unrelated changes - close enough
        // in the sequence of events that this unref could not be
        // ruled out as a contributing cause (GES's asset cache
        // lifecycle around ges_layer_add_asset() was never actually
        // confirmed, just assumed). A leak is recoverable; a
        // use-after-free is not. Do not re-add this unref without
        // first confirming GES's actual ownership contract here
        // (e.g. by testing under valgrind/ASan in isolation), not by
        // reasoning about it from documentation alone.
    } else {
        if (err) g_error_free(err);
    }
}

void TimelineEngine::invalidateAssetCache()
{
    // ClipBuilder::titleAsset() is deliberately NOT cleared - title clips are never
    // URI-asset-backed (ges_asset_request(GES_TYPE_TITLE_CLIP, ...), not
    // ges_uri_clip_asset_request_sync()) and can never be proxied, so
    // there is nothing for this reload to pick up for them.
    qDebug() << "TimelineEngine::invalidateAssetCache: dropping" << m_assetCache.size()
             << "cached assets (no rebuild)";
    m_assetCache.clear();
    m_assetFailures.clear();
}

void TimelineEngine::reloadAssets()
{
    invalidateAssetCache();

    // A setClips() call is already in flight (this is the reentrant case
    // setClips()'s own guard comment describes - a synchronous GES call
    // it made pumped the event loop, letting this reload fire mid-call).
    // Clearing m_assetCache above is still correct and sufficient here:
    // any clip the in-flight call hasn't added YET will see a cache miss
    // and re-resolve fresh (picking up whatever GES proxy was just
    // installed), and the in-flight call will itself set a correct, fully
    // up to date m_lastAppliedClips when it finishes.
    //
    // Do NOT also call setClips(m_lastAppliedClips) here - that was
    // confirmed live to be actively harmful, not just redundant: this
    // function reads m_lastAppliedClips as it stood BEFORE the in-flight
    // call started, so the request would route through setClips()'s
    // reentrancy guard and get snapshotted into m_pendingClips as STALE
    // data. That stale snapshot would then be replayed later (once the
    // in-flight call's "commited" signal fires), potentially overwriting
    // the in-flight call's own, newer, CORRECT result with it - observed
    // live as a spurious "replaying deferred clip list with 0 clips"
    // immediately after a real 60-clip rebuild had just completed
    // successfully. The only clips this skip can't freshen are ones the
    // in-flight call already added before this point ran - an accepted,
    // minor limitation (that one rebuild pass may not reflect a proxy
    // that finished installing mid-pass), far preferable to clobbering
    // an already-correct timeline.
    if (m_inSetClips) {
        qDebug() << "TimelineEngine::reloadAssets: setClips already in flight - "
                    "asset cache cleared, not re-queuing a (possibly stale) replay";
        return;
    }

    qDebug() << "TimelineEngine::reloadAssets: invalidating asset cache, forcing full rebuild"
             << "(" << m_lastAppliedClips.size() << "clips to replay)";
    m_hasAppliedClips = false;
    m_appliedClips.clear();
    m_clipObjects.clear();
    setClips(m_lastAppliedClips);
}

// Same derivation of the source path as addClipToGES(); title clips have none.
QStringList TimelineEngine::unresolvedAssetPaths(const QVariantList &clips) const
{
    QStringList out;
    for (const QString &path : NestedSource::mediaPaths(clips))
        if (!m_assetCache.contains(path) && !m_assetFailures.contains(path)) out << path;
    return out;
}

void TimelineEngine::onAssetLoaded(const QString &path, int status, quintptr asset,
                                   const QString &error, bool abandoned)
{
    if (status == AssetLoader::Ok && asset) {
        // Keep the one transfer-full reference per path, forever (never
        // unreffed). A late result from an abandoned thread is cached too, but
        // an existing entry is never replaced.
        if (!m_assetCache.contains(path)) {
            m_assetCache.insert(path, reinterpret_cast<GESAsset *>(asset));
            qDebug() << "TimelineEngine: asset resolved for" << path << "->"
                     << ges_asset_get_id(reinterpret_cast<GESAsset *>(asset));
        }
    } else if (!abandoned) {
        m_assetFailures.insert(path, { status == AssetLoader::Missing, error });
        if (status != AssetLoader::Missing)
            qWarning() << "TimelineEngine: media could not be loaded:" << path << error;
    }
    if (abandoned) {
        qWarning() << "TimelineEngine: abandoned load of" << path << "finished late, status" << status;
        return;
    }
    if (m_stallIgnorePath == path) m_stallIgnorePath.clear();
    checkMediaStall();
    resumeAssetWait();
}

void TimelineEngine::resumeAssetWait()
{
    if (!m_hasAssetWaitClips) return;
    if (!m_assetLoader->isIdle() || !m_assetLoader->cacheLockFree() || m_assetLoader->proxyPassActive()) return;
    // Copy out BEFORE clearing, like applyPendingClips(). setClips() re-gates
    // by itself (it can still find unresolved paths, e.g. after a reload).
    const QVariantList stash = m_assetWaitClips;
    m_assetWaitClips.clear();
    m_hasAssetWaitClips = false;
    setClips(stash);
    endRebuildIfIdle();
}

// A list that waited (for media, for a busy pipeline) and turned out to be the
// one already shown starts no commit, so nobody else would end the rebuild that
// was reported before it.
void TimelineEngine::endRebuildIfIdle()
{
    if (!m_reloadingAssets || m_commitPending || m_commitInFlight || m_hasPendingClips || m_hasAssetWaitClips) return;
    m_reloadingAssets = false;
    emit reloadingAssetsChanged();
    emit previewReady();
}

static constexpr qint64 kMediaStallMs = 5000;

void TimelineEngine::setMediaStalled(bool stalled, const QString &path, bool blocked)
{
    if (m_mediaLoadStalled == stalled && m_stalledMediaPath == path && m_mediaLoadBlocked == blocked) return;
    m_mediaLoadStalled = stalled;
    m_stalledMediaPath = path;
    m_mediaLoadBlocked = blocked;
    m_stalledMediaMountRoot = path.isEmpty() ? QString() : MediaPaths::mountRootFor(path);
    emit mediaLoadStalledChanged();
}

void TimelineEngine::checkMediaStall()
{
    const AssetLoader::CurrentJob job = m_assetLoader->currentJob();
    QString stalledPath;
    bool blocked = false;
    if (job.valid && job.runningMs > kMediaStallMs && job.path != m_stallIgnorePath) {
        stalledPath = job.path;
    } else if (!job.valid && m_assetLoader->canaryPendingMs() > kMediaStallMs
               && m_lastAbandonedPath != m_stallIgnorePath) {
        // The fresh loader thread is blocked in GES's cache lock, still held by
        // the abandoned (hung) load.
        stalledPath = m_lastAbandonedPath;
        blocked = true;
    }
    if (!stalledPath.isEmpty()) {
        if (!m_stallWarned.contains(stalledPath)) {
            m_stallWarned.insert(stalledPath);
            qWarning() << "TimelineEngine: media load stalled for more than" << kMediaStallMs / 1000
                       << "s on" << stalledPath;
        }
        setMediaStalled(true, stalledPath, blocked);
    } else {
        setMediaStalled(false, QString());
        if (m_assetLoader->isIdle() && m_assetLoader->cacheLockFree() && !m_assetLoader->proxyPassActive())
            m_mediaStallTimer->stop();
    }
}

QString TimelineEngine::speedMissing(bool sound) const
{
    const auto there = [](const char *name) {
        GstElementFactory *f = gst_element_factory_find(name);
        if (f) gst_object_unref(f);
        return f != nullptr;
    };
    if (!there("videorate")) return QStringLiteral("The videorate plugin of GStreamer is missing.");
    if (sound && !there("pitch")) return QStringLiteral("The sound needs GStreamer's soundtouch plugin, which is missing.");
    return {};
}

void TimelineEngine::skipStalledMedia(bool wholeDrive)
{
    const AssetLoader::CurrentJob job = m_assetLoader->currentJob();
    if (!job.valid) {
        qWarning() << "TimelineEngine::skipStalledMedia: no load in progress";
        return;
    }
    const QString path = job.path;
    const AssetFailure unreadable{ false, QStringLiteral("media did not respond and was skipped") };
    m_assetFailures.insert(path, unreadable);
    QStringList drop;
    if (wholeDrive) {
        const QString root = MediaPaths::mountRootFor(path);
        for (const QString &q : m_assetLoader->queuedPaths()) {
            if (MediaPaths::mountRootFor(q) == root) {
                drop << q;
                m_assetFailures.insert(q, unreadable);
            }
        }
        qWarning() << "TimelineEngine: skipping" << drop.size() << "more queued file(s) on" << root;
    }
    qWarning() << "TimelineEngine: skipping stalled media" << path;
    m_lastAbandonedPath = path;
    setMediaStalled(false, QString());
    m_assetLoader->abandonCurrentAndRestart(drop);
    if (!m_mediaStallTimer->isActive()) m_mediaStallTimer->start();
    // If nothing remains queued, resumeAssetWait() proceeds once the canary
    // reports the cache lock free (cacheLockFreed).
}

void TimelineEngine::abortMediaLoad()
{
    qWarning() << "TimelineEngine::abortMediaLoad: dropping parked clip list and queued loads";
    m_hasAssetWaitClips = false;
    m_assetWaitClips.clear();
    m_assetLoader->dropQueued();
    const AssetLoader::CurrentJob job = m_assetLoader->currentJob();
    m_stallIgnorePath = job.valid ? job.path : m_lastAbandonedPath;
    setMediaStalled(false, QString());
    // onCommitCompleted() skipped its ready work while the list was parked.
    if (m_reloadingAssets) {
        m_reloadingAssets = false;
        emit reloadingAssetsChanged();
    }
    emit timelineReady();
    emit previewReady();
}

void TimelineEngine::retryUnavailableMedia(const QVariantList &clips)
{
    // A setClips() call is in flight (a nested event-loop pump): try again
    // once it has returned instead of silently dropping the request.
    if (m_inSetClips) {
        QTimer::singleShot(0, this, [this, clips]() { retryUnavailableMedia(clips); });
        return;
    }
    m_assetFailures.clear();
    m_retryReload = true;
    // Same forced-rebuild preparation as reloadAssets() (skip the identical-
    // list short-circuit and the incremental fast paths).
    m_hasAppliedClips = false;
    m_appliedClips.clear();
    m_clipObjects.clear();
    setClips(clips);
}

// 15 s is far above a healthy rebuild+preroll of this project (~0.1 s rebuild,
// ~1 s preroll) and below the point where a user would give up and kill the app.
static constexpr int kPrerollWatchdogMs = 15000;

void TimelineEngine::startPrerollWatchdog()
{
    if (!m_prerollWatchdog) {
        m_prerollWatchdog = new QTimer(this);
        m_prerollWatchdog->setSingleShot(true);
        connect(m_prerollWatchdog, &QTimer::timeout, this, &TimelineEngine::onPrerollWatchdog);
    }
    m_prerollGl.start();
    m_prerollWatchdog->start(kPrerollWatchdogMs);
}

void TimelineEngine::stopPrerollWatchdog()
{
    if (m_prerollWatchdog) m_prerollWatchdog->stop();
}

void TimelineEngine::onPrerollWatchdog()
{
    if (!m_reloadingAssets && !m_awaitingPreroll) return; // nothing pending any more
    if (m_prerollGl.stillWorking()) {
        qDebug() << "Preroll watchdog: GL thread is still working - waiting on";
        m_prerollWatchdog->start(GlWorkload::kStepMs);
        return;
    }
    qWarning() << "Preroll watchdog: rebuilt timeline did not preroll within"
               << kPrerollWatchdogMs / 1000 << "s (strike" << m_watchdogStrikes + 1 << ")";
    m_awaitingPreroll = false;
    if (m_watchdogStrikes++ == 0) {
        // First strike: most likely a preview proxy the pipeline cannot use.
        // The Backend drops all proxies and re-triggers reloadAssets(), which
        // re-arms this watchdog for the rebuild from the originals.
        emit proxyRebuildStuck();
        // If nothing re-triggered a rebuild (no proxies were installed), the
        // timer below makes sure the UI is not left blocked.
        m_prerollGl.start();
        m_prerollWatchdog->start(kPrerollWatchdogMs);
        m_awaitingPreroll = true;
        return;
    }
    // Second consecutive strike, even without proxies: give up rather than
    // keep Play disabled behind a "switching..." indicator forever.
    m_watchdogStrikes = 0;
    if (m_reloadingAssets) {
        m_reloadingAssets = false;
        emit reloadingAssetsChanged();
    }
    emit error(QStringLiteral("The timeline preview could not be rebuilt (the pipeline did not start). "
                              "Try reopening the project; check the log for stream errors."));
    emit previewReady(); // gave up: nothing more to wait for
}

// Upper bound for any clip time field (seconds). Far above any real edit
// (~115 days), far below where seconds * GST_SECOND would overflow.
static constexpr double kMaxClipTimeSec = 1.0e7;

// The clip list can come from a hand-edited or corrupt project file. Every
// time field is later cast to GstClockTime (unsigned): a negative or NaN
// value would turn into a ~1.8e19 ns start/duration (and casting a negative
// double to an unsigned type is undefined behaviour). Clamp start/inpoint to
// [0, kMaxClipTimeSec]; a non-finite or out-of-range duration becomes 0,
// which addClipToGES() already skips. Returns the number of clips changed.
static int sanitizeClipTimes(QVariantList &clips)
{
    int fixed = 0;
    for (QVariant &v : clips) {
        QVariantMap m = v.toMap();
        bool changed = false;
        auto clampField = [&](const char *key, bool isDuration) {
            if (!m.contains(QLatin1String(key))) return;
            const double x = m.value(QLatin1String(key)).toDouble();
            double y = x;
            if (!std::isfinite(x)) y = 0.0;
            else if (isDuration) { if (x < 0.0 || x > kMaxClipTimeSec) y = 0.0; }
            else y = qBound(0.0, x, kMaxClipTimeSec);
            if (y != x || !std::isfinite(x)) { m.insert(QLatin1String(key), y); changed = true; }
        };
        clampField("startTime", false);
        clampField("sourceOffset", false);
        clampField("durationSeconds", true);
        if (changed) { v = m; ++fixed; }
    }
    return fixed;
}

void TimelineEngine::setClips(const QVariantList &clipsIn)
{
    QVariantList clipsSanitized = clipsIn;
    if (const int fixed = sanitizeClipTimes(clipsSanitized)) {
        qWarning() << "setClips:" << fixed << "clip(s) had a negative, non-finite or out-of-range "
                      "startTime/sourceOffset/durationSeconds - clamped (corrupt project data?)";
    }
    {   // the objects of the recordings that clips use, written in
        const CanvasSpec c = canvasFor(clipsSanitized);
        clipsSanitized = ObjectLinks::resolved(clipsSanitized, c.width, c.height, m_projectDir);
    }
    const QVariantList &clips = clipsSanitized;

    if (m_scrub) m_scrub->disarm();   // a clip edit must not leave a scrub grain pending
    // Reentrancy guard. Found empirically (proxy_build_plan.md Part J.4.4
    // live verification, 2026-11-04): ges_uri_clip_asset_request_sync()
    // (then called from the add loop below) pumped the Qt/GLib event loop
    // internally while it synchronously waited for asset discovery - so a
    // QTimer firing during that nested pump (here: BackendManager's proxy-
    // install coalescing timer -> reloadAssets() -> setClips() again) can
    // re-enter this function WHILE an outer call is still mid-teardown/
    // mid-add-loop. Confirmed live: reloadAssets() was observed reading
    // m_lastAppliedClips (and therefore replaying 0 clips) from INSIDE an
    // outer 60-clip setClips() call that hadn't reached its own
    // `m_lastAppliedClips = clips` assignment yet. Recursing into the
    // teardown/rebuild below here would risk the exact same class of
    // mid-rebuild GES structural corruption m_commitPending's deferral
    // exists to prevent (see that member's own comment) - so a reentrant
    // call is deferred through that SAME existing, already-trusted
    // mechanism instead of proceeding.
    // (That particular trigger is gone: asset discovery now runs on the
    // AssetLoader thread, so nothing in the add loop pumps the event loop
    // any more. The guard stays as a safety net for any other nested pump.)
    if (m_inSetClips) {
        qWarning() << "TimelineEngine::setClips: reentrant call detected (a synchronous "
                      "GES call pumped the event loop mid-call) - deferring instead of "
                      "recursing into the teardown/rebuild below.";
        m_pendingClips = clips;
        m_hasPendingClips = true;
        m_hasAssetWaitClips = false;   // older than this list
        m_assetWaitClips.clear();
        m_pendingClipsTimer->start();
        return;
    }
    struct ReentrancyGuard {
        bool &flag;
        explicit ReentrancyGuard(bool &f) : flag(f) { flag = true; }
        ~ReentrancyGuard() { flag = false; }
    } reentrancyGuard(m_inSetClips);

    qDebug() << "setClips called with" << clips.size() << "clips";

    // Perf instrumentation only (Stage 4/5 prep, Step 0-lite) - no behavior
    // change. Phase boundaries are logged at the end, once we know whether
    // this call actually reaches the teardown/rebuild below or returns
    // early via one of the guards above.
    QElapsedTimer perfTimer;
    perfTimer.start();
    qint64 tTeardownStart = 0, tAddStart = 0, tCommitCallStart = 0, tCommitCallEnd = 0;

    if (!m_pipeline) {
        qDebug() << "setClips: No pipeline - emitting timelineReady anyway";
        m_resumePlayAfterDecoderChange = false;
        m_playRequestedAfterCommit = false;
        emit timelineReady();
        return;
    }

    // ASSET GATE. addClipToGES() never discovers media itself (discovery can
    // hang for minutes on a dead disk), so every URI-clip source in this
    // list must already be resolved - cached in m_assetCache or remembered
    // as unavailable in m_assetFailures. Anything else goes to the
    // AssetLoader thread and this list is parked (latest wins, same
    // semantics as m_pendingClips) until the results are in; resumeAssetWait()
    // replays it. While the loader is busy at all, or right after a stuck
    // thread was abandoned and its GES cache-lock canary has not returned,
    // ANY list waits: other GES asset requests (title/effect/transition
    // assets) would block on GES's global cache lock, which a hung load can
    // hold. No timelineReady is emitted for a parked list.
    if (clips.isEmpty()) {
        // Project load/new project starts with an empty list: forget old
        // missing/unreadable results and any parked list.
        m_assetFailures.clear();
        m_hasAssetWaitClips = false;
        m_assetWaitClips.clear();
    } else {
        const QStringList unresolved = unresolvedAssetPaths(clips);
        // A proxy installation pass is in flight: resolving an original's asset
        // now would cache it before its proxy is installed, so nothing is
        // requested until the pass ends (proxyPassEnded replays this list).
        const bool proxyPass = m_assetLoader->proxyPassActive();
        if (!unresolved.isEmpty() || !m_assetLoader->isIdle() || !m_assetLoader->cacheLockFree() || proxyPass) {
            qDebug() << "setClips: waiting for" << unresolved.size()
                     << "asset(s) from the loader" << (proxyPass ? "(proxy installation pass running)" : "")
                     << "- parking this clip list (" << clips.size() << "clips)";
            if (!proxyPass) {
                m_assetLoader->enqueue(unresolved, m_retryReload);
                m_retryReload = false;
            }
            m_assetWaitClips = clips;
            m_hasAssetWaitClips = true;
            m_stallIgnorePath.clear();   // a new request waits again: report a stall again
            // This list supersedes any older list deferred into m_pendingClips
            // (latest wins - the old deferral block overwrote it the same way).
            // Left in place, a stale list (e.g. the empty one project switching
            // sends first) would be replayed by applyPendingClips() and clear a
            // timeline the new project is about to fill - live SIGSEGV in libges.
            // The parked list itself is replayed through setClips() by
            // resumeAssetWait(), which re-runs the deferral checks.
            m_hasPendingClips = false;
            m_pendingClips.clear();
            m_pendingClipsTimer->stop();
            if (!m_mediaStallTimer->isActive()) m_mediaStallTimer->start();
            return;
        }
        m_hasAssetWaitClips = false;
        m_assetWaitClips.clear();
        m_retryReload = false;
    }

    // In-place effect edits (enable/disable): applied on the live GES objects
    // with no teardown, so they need neither the commit-pending deferral nor
    // the rebuild below. Anything it cannot handle falls through unchanged.
    if (tryApplyLiveEffectChanges(clips)) return;
    // Same for a wipe's softness/direction (border/invert).
    if (tryApplyLiveTransitionChanges(clips)) return;

    // A previous commit has NOT been confirmed by GES yet (its "commited"
    // signal has not fired on the streaming thread). Everything below this
    // point tears down the live GES clip graph and rebuilds it - including
    // ensureLayers(), which removes clips and whole layers. Doing that
    // mid-commit freed GESTrackElements while decodebin was still driving
    // signal callbacks into them, which is the confirmed cause of a live
    // SIGSEGV (GES_IS_EXTRACTABLE / GES_IS_URI_SOURCE_ASSET assertion
    // failures followed by a crash deep inside a playbin signal handler).
    // Snapshot the request and replay it from onCommitCompleted() once
    // that confirmation arrives.
    //
    // isBusyAsync() (an async watchdog is armed: a seek, a pause/state
    // change, or a previous commit has NOT reported ASYNC_DONE yet) is
    // exactly the same hazard and must be deferred the same way. Confirmed
    // live on 2026-10-13 under gdb: previously only the ges_timeline_commit()
    // at the END of this function was deferred in that case ("Pipeline busy,
    // deferring commit"), while the teardown+rebuild above it still ran
    // immediately - so ges_layer_remove_clip() disposed GESTrackElements
    // (and with them the GESUriSource structs that GES passes as user_data
    // to the signal handlers it connects on each clip's uridecodebin) while
    // those decodebins were still prerolling the in-flight operation on
    // their own streaming threads. The decodebin/typefind thread then
    // invoked that handler with the freed GESUriSource: self->element read
    // back as 0xb, ges_extractable_get_asset(0xb) dereferenced it and
    // SIGSEGV'd in the "typefind:sink" thread (GES-CRITICAL
    // GES_IS_EXTRACTABLE assertion first, then the crash).
    bool asyncInFlight = isBusyAsync();

    // Found empirically (proxy_build_plan.md Part J.4.4, live crash
    // 2026-11-04): neither m_commitPending nor isBusyAsync() (an async
    // *watchdog timer* flag - seek/pause/commit-confirmation specific)
    // says anything about whether the pipeline is actually mid-PLAYBACK
    // right now. A user who clicked Play, with no seek/commit watchdog
    // currently armed, hit a live SIGSEGV when a reloadAssets()-triggered
    // full rebuild tore down 66 real GES clips' underlying GstElements
    // while the pipeline was actively streaming data through their
    // decoders on the streaming thread - crash deep inside libges/
    // libgstreamer during gst_element_add_pad's signal emission for a
    // decoder that was mid-autoplug. Exactly the same class of hazard
    // m_commitPending's own deferral exists to prevent (see that
    // member's comment), just not one either existing flag covered.
    GstState pipelineState = GST_STATE_NULL;
    GstState pipelinePending = GST_STATE_VOID_PENDING;
    gst_element_get_state(GST_ELEMENT(m_pipeline), &pipelineState, &pipelinePending, 0);
    // Not just the CURRENT state: right after play() the pipeline sits at
    // PAUSED with PLAYING pending (play() arms no async watchdog), and a
    // teardown in that window races the streaming threads exactly like a
    // teardown while PLAYING (reproduced 2026-11-18: play() immediately
    // followed by reloadAssets() reached the live teardown with
    // state=PAUSED pending=PLAYING m_playing=true). m_playing covers the
    // user-facing "playing" intent as well.
    bool pipelinePlaying = (pipelineState == GST_STATE_PLAYING)
                           || (pipelinePending == GST_STATE_PLAYING)
                           || m_playing;

    if (asyncInFlight || pipelinePlaying) {
        // ...but only if there is actually something live to tear down. With
        // an empty GES timeline no decodebin exists that a streaming thread
        // could still be using, so applying immediately is safe - and it
        // keeps project load (whose first real setClips() lands while the
        // startup wake-up/seek watchdog is still armed, with nothing to
        // report ASYNC_DONE for an empty composition) from having to wait
        // out that watchdog before the project appears.
        guint liveClips = 0;
        for (GESLayer *layer : m_layers.values()) {
            GList *l = ges_layer_get_clips(layer);
            liveClips += g_list_length(l);
            g_list_free_full(l, gst_object_unref);
        }
        if (liveClips == 0) {
            qDebug() << "setClips: async op in flight or pipeline playing, but the GES "
                        "timeline is empty - nothing to tear down, applying immediately";
            asyncInFlight = false;
            pipelinePlaying = false;
        }
    }

    if (m_commitPending || m_commitInFlight || asyncInFlight || pipelinePlaying) {
        qDebug() << "setClips:" << ((m_commitPending || m_commitInFlight) ? "commit still in flight"
                                    : asyncInFlight ? "pipeline async op still in flight"
                                    : "pipeline is actively PLAYING")
                 << "- deferring this clip list (" << clips.size() << "clips)";
        m_pendingClips = clips;
        m_hasPendingClips = true;
        m_pendingClipsTimer->start();
        return;
    }

    // No-op short-circuit: an identical clip list to what's already live
    // needs no teardown/rebuild/commit at all. Guarded by m_hasAppliedClips
    // so the very first call (m_lastAppliedClips still default-empty) is
    // never mistaken for "already matches".
    // The canvas (size/fps) the track caps were last built with must be
    // unchanged too: re-loading a project with another frame size would
    // otherwise keep the old canvas. A difference takes the full rebuild
    // below, which is the only path that sets the restriction caps.
    m_nestedCanvas = canvasFor(clips);
    const bool canvasUnchanged = (m_nestedCanvas == m_builtCanvas);
    if (m_hasAppliedClips && !canvasUnchanged) {
        qDebug() << "setClips: canvas changed since the last build - full rebuild";
    }
    if (m_hasAppliedClips && canvasUnchanged && clips == m_lastAppliedClips) {
        qDebug() << "setClips: identical to last applied clip list - skipping rebuild";
        emit timelineReady();
        return;
    }

    // === Stage 4/5 prep, Steps 2+3+4: add/remove/trim incremental fast path ===
    // If the new list differs from the previous applied set ONLY by
    // clips disappearing (Step 2), clips appearing (Step 3), and/or
    // surviving clips whose ONLY changes are timing (startTime/
    // durationSeconds/sourceOffset - Step 4), skip the full teardown+
    // rebuild below and apply exactly that delta: remove, add, and
    // mutate the timing clips in place via ges_timeline_element_
    // set_start/set_duration/set_inpoint. A survivor whose itemPath/
    // trackId/hasVideo/hasAudio changed (asset swap or track switch) is
    // NOT handled here - that falls straight through to the existing
    // full rebuild (Steps 5+ territory).
    bool tookIncrementalFastPath = false;
    qint64 fastPathMaxDuration = 0;
    if ((m_incrementalRemoveEnabled || m_incrementalAddEnabled || m_incrementalTrimEnabled) && m_hasAppliedClips && canvasUnchanged) {
        QSet<QString> newClipIds;
        bool allHaveId = true;
        for (const QVariant &clipVar : clips) {
            QString cid = clipVar.toMap().value("clipId").toString();
            if (cid.isEmpty()) { allHaveId = false; break; }
            newClipIds.insert(cid);
        }

        if (!allHaveId) {
            qDebug() << "setClips: [fast path diag] bailing - a clip in the new list has no clipId";
        }

        if (allHaveId) {
            QStringList removedIds;
            for (auto it = m_appliedClips.constBegin(); it != m_appliedClips.constEnd(); ++it) {
                if (!newClipIds.contains(it.key())) removedIds.append(it.key());
            }
            QList<QVariant> addedClipVars;
            for (const QVariant &clipVar : clips) {
                QString cid = clipVar.toMap().value("clipId").toString();
                if (!m_appliedClips.contains(cid)) addedClipVars.append(clipVar);
            }
            // clipId -> new clip map, filled in during the classification
            // pass below for survivors whose only changes are timing.
            QHash<QString, QVariantMap> timingChangedClips;
            // clipId -> new trackId, for survivors whose ONLY non-timing
            // change is trackId (a drag onto a different, already-
            // existing track). May overlap with timingChangedClips (a
            // clip can move in time AND track in the same edit).
            QHash<QString, QString> trackChangedClips;

            bool disqualified = false;
            if (!removedIds.isEmpty() && !m_incrementalRemoveEnabled) {
                qDebug() << "setClips: [fast path diag] bailing - removals present but"
                         << "m_incrementalRemoveEnabled is false";
                disqualified = true;
            }
            if (!disqualified && !addedClipVars.isEmpty() && !m_incrementalAddEnabled) {
                qDebug() << "setClips: [fast path diag] bailing - additions present but"
                         << "m_incrementalAddEnabled is false";
                disqualified = true;
            }

            // Classify every SURVIVING clip (present in both old and
            // new): "core" fields (itemPath/trackId/hasVideo/hasAudio)
            // changing disqualifies the whole call (asset swap/track
            // switch is Steps 5+ territory, not handled here). "timing"
            // fields (startTime/durationSeconds/sourceOffset) changing
            // alone is Step 4's job - collected for in-place mutation
            // below instead of disqualifying.
            if (!disqualified) {
                for (const QVariant &clipVar : clips) {
                    QVariantMap m = clipVar.toMap();
                    QString cid = m.value("clipId").toString();
                    if (!m_appliedClips.contains(cid)) continue; // addition, handled separately
                    const QVariantMap &applied = m_appliedClips.value(cid);

                    // Normalize to match what addClipToGES() actually
                    // stores in m_appliedClips: the itemPath there is
                    // the file:// PREFIX-STRIPPED value, and numeric
                    // fields can arrive as either int or double
                    // QVariants depending on how QML happened to box a
                    // whole number - comparing the raw QVariants
                    // directly made "/x.mp4" != "file:///x.mp4" and
                    // double(0) != int(0), so the fast path never
                    // actually matched on any real edit. Compare the
                    // semantic value instead.
                    QString newPath = m.value("itemPath").toString();
                    if (newPath.startsWith("file://")) newPath = newPath.mid(7);

                    // (setClips() first tries tryApplyLiveEffectChanges():
                    // enable/disable-only effect edits never reach here.)
                    // effects folded into "core" rather than its own
                    // category: an effects-only change forces the full
                    // teardown+rebuild path below, which is the only path
                    // that calls ClipEffects::applyToClip() (right after
                    // ges_layer_add_asset() recreates the clip) - there is
                    // no in-place "re-apply effects to a live clip" step
                    // in the fast path, so disqualifying here is simpler
                    // and safer than adding one just for this.
                    bool coreChanged =
                        applied.value("itemPath").toString() != newPath ||
                        // Same defaults as addClipToGES() (missing = true).
                        applied.value("hasVideo").toBool() != m.value("hasVideo", true).toBool() ||
                        applied.value("hasAudio").toBool() != m.value("hasAudio", true).toBool() ||
                        // The speed elements take a new rate only while they are stopped.
                        qAbs(applied.value("speed", 1.0).toDouble() - ClipBuilder::speedOf(m)) > 1e-9 ||
                        applied.value("effects").toString() != m.value("effects", "").toString() ||
                        // titleParams/clipKind for exactly the same reason
                        // as effects above: the fast path never re-applies
                        // child properties, and a clipKind flip changes
                        // which GES asset the clip is built from at all.
                        applied.value("clipKind").toString() != m.value("clipKind", "").toString() ||
                        applied.value("titleParams").toString() != m.value("titleParams", "").toString() ||
                        // A changed inner timeline: the nested clip is built anew.
                        applied.value("nestedClips").toList() != m.value("nestedClips").toList() ||
                        // A transition wipe-shape change: the vtype is
                        // only ever set by applyTransitionTypes() on the
                        // full-rebuild path below, so a fast-path apply
                        // would leave the live transition at its old shape.
                        applied.value("wipeNick").toString() != wipeNickFor(m) ||
                        // Same for the wipe softness/direction.
                        applied.value("wipeParams").toString() != wipeParamsFor(m);
                    if (coreChanged) {
                        qDebug() << "setClips: [fast path diag] bailing - clipId" << cid
                                 << "core field mismatch. applied:" << applied
                                 << "vs new:" << m;
                        disqualified = true;
                        break;
                    }

                    QString newTrackId = m.value("trackId").toString();
                    if (applied.value("trackId").toString() != newTrackId) {
                        if (!m_incrementalTrackChangeEnabled) {
                            qDebug() << "setClips: [fast path diag] bailing - clipId" << cid
                                     << "track changed but m_incrementalTrackChangeEnabled is false";
                            disqualified = true;
                            break;
                        }
                        trackChangedClips.insert(cid, newTrackId);
                    }

                    // Compared with a 1 us tolerance, not exactly: the
                    // recorded durationSeconds is read back from GES
                    // (whole nanoseconds), so for any non-ns-aligned
                    // duration (e.g. a Kdenlive import at 29.97 fps) an
                    // exact compare flagged EVERY clip as timing-changed
                    // on every edit. 1 us is far below one frame.
                    auto timeDiffers = [](double a, double b) { return qAbs(a - b) > 1e-6; };
                    bool sourceOffsetChanged =
                        timeDiffers(applied.value("sourceOffset").toDouble(), m.value("sourceOffset").toDouble());
                    bool timingChanged =
                        timeDiffers(applied.value("startTime").toDouble(), m.value("startTime").toDouble()) ||
                        timeDiffers(applied.value("durationSeconds").toDouble(), m.value("durationSeconds").toDouble()) ||
                        sourceOffsetChanged;
                    // A keyframed top-effect param's control-source time
                    // base is CLIP-START-relative (see ClipEffects.cpp's
                    // applyAnimation()), derived from the clip's inpoint
                    // at the moment the effect is applied - the fast path
                    // below only calls ges_timeline_element_set_inpoint()
                    // on the live element, it never re-applies effects,
                    // so a head trim (inpoint change) on a clip with
                    // keyframed effects would leave the automation
                    // mis-anchored against the new cut point. Force the
                    // full rebuild instead, which re-derives the offset
                    // correctly via applyToClip(). Only a sourceOffset
                    // (inpoint) change matters here - a plain move/tail-
                    // trim never touches inpoint, so it stays on the fast
                    // path. "\"kf\"" is a cheap, sufficient substring
                    // check: that exact sequence can't appear anywhere
                    // else in this JSON (keys/types are fixed, drawn from
                    // the registry).
                    if (sourceOffsetChanged && m.value("effects", "").toString().contains(QLatin1String("\"kf\""))) {
                        qDebug() << "setClips: [fast path diag] bailing - clipId" << cid
                                 << "sourceOffset changed with keyframed effects present";
                        disqualified = true;
                        break;
                    }
                    if (timingChanged) {
                        if (!m_incrementalTrimEnabled) {
                            qDebug() << "setClips: [fast path diag] bailing - clipId" << cid
                                     << "timing changed but m_incrementalTrimEnabled is false";
                            disqualified = true;
                            break;
                        }
                        timingChangedClips.insert(cid, m);
                    }
                }
            }
            // Escape hatch: every removed/timing-changed clipId needs a
            // live cached object, or this bails to the full rebuild
            // rather than guessing.
            if (!disqualified && !removedIds.isEmpty()) {
                for (const QString &cid : removedIds) {
                    if (!m_clipObjects.value(cid, nullptr)) {
                        qDebug() << "setClips: [fast path diag] bailing - removed clipId" << cid
                                 << "has no cached GESClip*";
                        disqualified = true;
                        break;
                    }
                    QString trackId = m_appliedClips.value(cid).value("trackId").toString();
                    if (!m_layers.contains(trackId)) {
                        qDebug() << "setClips: [fast path diag] bailing - removed clipId" << cid
                                 << "has unresolvable trackId" << trackId;
                        disqualified = true;
                        break;
                    }
                }
            }
            if (!disqualified && !timingChangedClips.isEmpty()) {
                for (auto it = timingChangedClips.constBegin(); it != timingChangedClips.constEnd(); ++it) {
                    if (!m_clipObjects.value(it.key(), nullptr)) {
                        qDebug() << "setClips: [fast path diag] bailing - timing-changed clipId"
                                 << it.key() << "has no cached GESClip*";
                        disqualified = true;
                        break;
                    }
                }
            }
            // Track-changed clips need a live cached object AND the
            // target layer to already exist (the fast path never calls
            // ensureLayers() - a drag onto a brand-new track must go
            // through the full rebuild instead).
            if (!disqualified && !trackChangedClips.isEmpty()) {
                for (auto it = trackChangedClips.constBegin(); it != trackChangedClips.constEnd(); ++it) {
                    if (!m_clipObjects.value(it.key(), nullptr)) {
                        qDebug() << "setClips: [fast path diag] bailing - track-changed clipId"
                                 << it.key() << "has no cached GESClip*";
                        disqualified = true;
                        break;
                    }
                    if (!m_layers.contains(it.value())) {
                        qDebug() << "setClips: [fast path diag] bailing - track-changed clipId"
                                 << it.key() << "target trackId" << it.value() << "has no existing layer";
                        disqualified = true;
                        break;
                    }
                }
            }
            // Additions need their target layer to already exist (the
            // fast path never calls ensureLayers()) - a clip destined
            // for a brand-new track must go through the full rebuild.
            if (!disqualified && !addedClipVars.isEmpty()) {
                for (const QVariant &clipVar : addedClipVars) {
                    QString trackId = clipVar.toMap().value("trackId").toString();
                    if (!m_layers.contains(trackId)) {
                        qDebug() << "setClips: [fast path diag] bailing - added clip's trackId"
                                 << trackId << "has no existing layer";
                        disqualified = true;
                        break;
                    }
                }
            }
            // Stage 4/5 prep, Step 6 hardening: a removal or addition
            // can involve a transition boundary without any SURVIVING
            // clip's own fields changing at all - confirmed live via a
            // split of a dissolve-participating clip (2 removed, 4
            // added, 0 timing/track-changed): GES's auto-transition did
            // NOT recompute correctly (the transition clip list stayed
            // byte-identical before/after per the Step 6 diagnostic
            // log), leaving a stale transition and visibly overlapping
            // clips - while a full rebuild handles the exact same edit
            // correctly (it always has). Per the staged plan's own
            // fallback for this situation: force a full rebuild whenever
            // a transition boundary might be involved, rather than try
            // to characterize exactly which adds/removes are "safe" -
            // scoped to adds/removes only, since Step 4/5's timing/
            // track-change-only deltas were separately live-tested
            // clean even with unrelated transitions elsewhere.
            if (!disqualified && (!removedIds.isEmpty() || !addedClipVars.isEmpty())) {
                for (const QVariant &clipVar : clips) {
                    if (clipVar.toMap().value("hasTransition", false).toBool()) {
                        qDebug() << "setClips: [fast path diag] bailing - a removal/addition is present"
                                 << "alongside a clip with hasTransition=true - forcing full rebuild"
                                 << "(Step 6: auto-transition not confirmed correct for this combination;"
                                 << "GesTransitions::applyTransitionTypes() below also only runs on this"
                                 << "full-rebuild path, so relaxing this guard needs re-plumbing that too)";
                        disqualified = true;
                        break;
                    }
                }
            }

            if (removedIds.isEmpty() && addedClipVars.isEmpty() && timingChangedClips.isEmpty()
                    && trackChangedClips.isEmpty() && !disqualified) {
                qDebug() << "setClips: [fast path diag] no delta detected -"
                         << "falling through to full rebuild (expected if nothing actually changed)";
            }

            if (!disqualified && (!removedIds.isEmpty() || !addedClipVars.isEmpty() || !timingChangedClips.isEmpty()
                    || !trackChangedClips.isEmpty())) {
                qDebug() << "setClips: incremental fast path -" << removedIds.size()
                         << "removed," << addedClipVars.size() << "added," << timingChangedClips.size()
                         << "timing-changed," << trackChangedClips.size() << "track-changed";

                // Stage 4/5 prep, Step 6: auto-transition verification.
                // No new behavior - just logs every GES_IS_TRANSITION_CLIP()
                // in every layer before and after this delta, so it's
                // visible from the log whether GES's own auto-transition
                // created/removed/resized the right ones in response to
                // an in-place Step 4/5 mutation (which has never been
                // exercised before this stage - every prior edit always
                // went through a full teardown+rebuild, where auto-
                // transition is already known to work correctly).
                auto logTransitionClips = [this](const char *label) {
                    int total = 0;
                    QStringList details;
                    for (auto layerIt = m_layers.constBegin(); layerIt != m_layers.constEnd(); ++layerIt) {
                        GList *layerClips = ges_layer_get_clips(layerIt.value());
                        for (GList *l = layerClips; l != NULL; l = l->next) {
                            if (GES_IS_TRANSITION_CLIP(l->data)) {
                                total++;
                                GESTimelineElement *elem = GES_TIMELINE_ELEMENT(l->data);
                                double s = (double)GES_TIMELINE_ELEMENT_START(elem) / GST_SECOND;
                                double d = (double)GES_TIMELINE_ELEMENT_DURATION(elem) / GST_SECOND;
                                details << QString("%1@%2+%3").arg(layerIt.key()).arg(s).arg(d);
                            }
                        }
                        g_list_free_full(layerClips, gst_object_unref);
                    }
                    qDebug() << "setClips: [fast path][Step 6 diag]" << label
                             << "- transition clip count:" << total << "details:" << details;
                };
                logTransitionClips("BEFORE this delta");

                // Same hang as the full-rebuild quiesce below (see its
                // comment): an in-place timing change that shrinks an
                // overlap to nothing makes GES dispose the auto-transition
                // right here (ges_video_transition_dispose -> _release_pad
                // -> gst_pad_set_active), and while the pipeline sits
                // PAUSED with the playhead inside that overlap the call
                // blocks forever on the parked mixer pad's stream lock.
                // Reproduced live (2026-11-20) by removing a dissolve with
                // the playhead parked in it. Quiesce to READY first whenever
                // a clip this delta touches currently overlaps a GES
                // transition on its layer; onCommitCompleted's dormant
                // branch re-prerolls and m_nextSeek restores the position,
                // exactly as on the full path. Edits away from transitions
                // keep the cheap path.
                if (m_pipeline && !m_playing) {
                    QSet<QString> touched;
                    for (auto it = timingChangedClips.constBegin(); it != timingChangedClips.constEnd(); ++it) touched.insert(it.key());
                    for (auto it = trackChangedClips.constBegin(); it != trackChangedClips.constEnd(); ++it) touched.insert(it.key());
                    for (const QString &cid : removedIds) touched.insert(cid);
                    // A nested timeline has mixers and transitions of its own.
                    bool touchesTransition = false;
                    for (const QString &cid : touched)
                        if (m_appliedClips.value(cid).value("clipKind") == QLatin1String("timeline")) touchesTransition = true;
                    for (auto layerIt = m_layers.constBegin(); layerIt != m_layers.constEnd() && !touchesTransition; ++layerIt) {
                        GList *layerClips = ges_layer_get_clips(layerIt.value());   // new refs
                        for (GList *l = layerClips; l && !touchesTransition; l = l->next) {
                            if (!GES_IS_TRANSITION_CLIP(l->data)) continue;
                            GESTimelineElement *te = GES_TIMELINE_ELEMENT(l->data);
                            const double ts = (double)GES_TIMELINE_ELEMENT_START(te) / GST_SECOND;
                            const double tend = ts + (double)GES_TIMELINE_ELEMENT_DURATION(te) / GST_SECOND;
                            for (const QString &cid : touched) {
                                const QVariantMap &a = m_appliedClips.value(cid);
                                if (a.value("trackId").toString() != layerIt.key()) continue;
                                const double cs = a.value("startTime").toDouble();
                                const double ce = cs + a.value("durationSeconds").toDouble();
                                if (cs < tend - 1e-6 && ce > ts + 1e-6) { touchesTransition = true; break; }
                            }
                        }
                        g_list_free_full(layerClips, gst_object_unref);
                    }
                    if (touchesTransition) {
                        GstState curState = GST_STATE_NULL, pendState = GST_STATE_VOID_PENDING;
                        gst_element_get_state(GST_ELEMENT(m_pipeline), &curState, &pendState, 0);
                        if (curState == GST_STATE_PAUSED && pendState == GST_STATE_VOID_PENDING) {
                            qDebug() << "setClips: [fast path] quiesce - PAUSED -> READY (delta touches a transition)";
                            removeAsyncTimeout();
                            drInvalidate();
                            if (gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_READY) == GST_STATE_CHANGE_FAILURE) {
                                qWarning() << "setClips: [fast path] quiesce to READY failed (may hang)";
                            } else {
                                m_restoreAfterQuiesce = true;
                                abandonInFlightCommitAfterReady("setClips fast-path quiesce");
                            }
                        } else {
                            qWarning() << "setClips: [fast path] delta touches a transition but pipeline state is"
                                       << curState << "pending" << pendState << "- not quiescing";
                        }
                    }
                }

                tTeardownStart = perfTimer.elapsed();
                const quint64 retainedBeforeFast = m_retainedTotal;
                for (const QString &cid : removedIds) {
                    GESClip *clip = m_clipObjects.take(cid);
                    QString trackId = m_appliedClips.value(cid).value("trackId").toString();
                    GESLayer *layer = m_layers.value(trackId, nullptr);
                    if (layer && clip) removeClipFromLayer(layer, clip);
                    m_appliedClips.remove(cid);
                }
                if (m_retainSources && !removedIds.isEmpty())
                    qDebug() << "RETAIN: holding" << m_retainedSources.size() << "GES sources (+"
                             << (m_retainedTotal - retainedBeforeFast) << "this fast-path removal)";

                bool anyMutationRefused = false;

                // In-place track change (Step 5), applied BEFORE timing
                // changes: a clip moving to a different track needs to
                // be re-parented first so any subsequent set_start()/
                // set_duration() on it is validated against its NEW
                // layer's neighbors, not its old one's.
                for (auto it = trackChangedClips.constBegin(); it != trackChangedClips.constEnd(); ++it) {
                    const QString &cid = it.key();
                    const QString &newTrackId = it.value();
                    GESClip *clip = m_clipObjects.value(cid);
                    GESLayer *newLayer = m_layers.value(newTrackId, nullptr);
                    GError *moveErr = nullptr;
                    qDebug() << "setClips: [fast path] in-place track change for clipId" << cid
                             << "->" << newTrackId;
                    if (!ges_clip_move_to_layer_full(clip, newLayer, &moveErr)) {
                        // Same reasoning as a refused timing update
                        // (see below): GES correctly refused an invalid
                        // placement on the new layer (e.g. an overlap
                        // that only resolves once a linked partner also
                        // moves). Abort the whole fast path for this
                        // call - m_appliedClips must not advance to a
                        // trackId GES never actually applied.
                        qWarning() << "setClips: [fast path] in-place track change REFUSED by GES for clipId"
                                   << cid << "-" << (moveErr ? moveErr->message : "no error message")
                                   << "- aborting fast path for this call, falling back to full rebuild";
                        if (moveErr) g_error_free(moveErr);
                        anyMutationRefused = true;
                        continue;
                    }
                    m_appliedClips[cid]["trackId"] = newTrackId;
                }

                // In-place timing mutation (Step 4). Per-clip ordering:
                // shrink duration BEFORE moving start (a smaller span at
                // the OLD start can only be a subset of both the old and
                // new span, so it can never newly overlap a neighbor);
                // grow duration AFTER moving start (same reasoning,
                // applied to the new start). A plain move (duration
                // unchanged) or a plain resize (start unchanged) takes
                // either branch harmlessly since the other setter call
                // is just a same-value no-op. Cross-clip ordering between
                // DIFFERENT clips changing in the same call is NOT
                // specially sequenced - today's QML edit paths never
                // ripple-resize multiple clips at once, only ripple-MOVE
                // (same duration, shifted start), which this ordering
                // already covers regardless of inter-clip sequencing.
                for (auto it = timingChangedClips.constBegin(); !anyMutationRefused && it != timingChangedClips.constEnd(); ++it) {
                    const QString &cid = it.key();
                    const QVariantMap &m = it.value();
                    GESClip *clip = m_clipObjects.value(cid);
                    GESTimelineElement *elem = GES_TIMELINE_ELEMENT(clip);
                    QVariantMap &applied = m_appliedClips[cid];

                    double oldDuration = applied.value("durationSeconds").toDouble();
                    double newStart = m.value("startTime").toDouble();
                    double newDuration = m.value("durationSeconds").toDouble();
                    double newInPoint = m.value("sourceOffset").toDouble();

                    // Don't pre-clamp newDuration against the asset's
                    // discovered duration here - same reasoning as
                    // addClipToGES(): GstDiscoverer can slightly under-
                    // report a source's real duration, which used to
                    // cause a spurious shrink even when the requested
                    // duration is genuinely playable. Raise max-duration
                    // up front so the set_duration() calls below aren't
                    // refused outright by GES's own (correct) current
                    // max-duration, then verify/recover afterwards.
                    QString clipId = cid;
                    double requestedNewDuration = newDuration;
                    const TimeConv::Span newSpan = TimeConv::span(newStart, newDuration);
                    const GstClockTime newInPointNs = TimeConv::secToNs(newInPoint);
                    const GstClockTime newMediaEnd = newInPointNs + mediaLength(newSpan.duration, applied.value("speed", 1.0).toDouble());
                    ges_timeline_element_set_max_duration(elem, newMediaEnd);

                    qDebug() << "setClips: [fast path] in-place timing update for clipId" << cid
                             << "start" << applied.value("startTime").toDouble() << "->" << newStart
                             << "duration" << oldDuration << "->" << newDuration
                             << "inpoint" << applied.value("sourceOffset").toDouble() << "->" << newInPoint;

                    gboolean ok = TRUE;
                    // A head EXTENSION (transition made from B's handle,
                    // left-trim outward) lowers the inpoint while the
                    // duration grows: with the old, higher inpoint still in
                    // place, inpoint + new duration exceeds the max-duration
                    // set above and GES refuses the duration - every such
                    // edit fell back to a full rebuild. Lowering the
                    // inpoint first can never exceed it (inpoint only
                    // decreases, duration unchanged at that moment); a
                    // RAISED inpoint keeps the original "after" order,
                    // which is valid for the same reason in reverse.
                    const double oldInPoint = applied.value("sourceOffset").toDouble();
                    const bool inpointFirst = newInPoint < oldInPoint;
                    if (inpointFirst)
                        ok = ges_timeline_element_set_inpoint(elem, newInPointNs) && ok;
                    if (newDuration <= oldDuration) {
                        ok = ges_timeline_element_set_duration(elem, newSpan.duration) && ok;
                        ok = ges_timeline_element_set_start(elem, newSpan.start) && ok;
                    } else {
                        ok = ges_timeline_element_set_start(elem, newSpan.start) && ok;
                        ok = ges_timeline_element_set_duration(elem, newSpan.duration) && ok;
                    }
                    if (!inpointFirst)
                        ok = ges_timeline_element_set_inpoint(elem, newInPointNs) && ok;
                    // (what goes by the time of the recording: Clean Voice, a grade)
                    if (GES_IS_CLIP(elem)) ClipEffects::setGradeTimeOffset(GES_CLIP(elem));

                    if (!ok) {
                        // GES correctly refused an invalid intermediate
                        // placement (e.g. a ripple-move where multiple
                        // clips' new positions only become non-
                        // overlapping once ALL of them have moved, but
                        // this one was applied before a neighbor still
                        // sitting at its old position vacated the
                        // target span - iteration order here is
                        // QHash's, not time-sorted). This is NOT a
                        // crash and not corruption - but m_appliedClips
                        // must NOT be advanced to the refused value, or
                        // its bookkeeping would silently diverge from
                        // the real (unchanged) GES state forever. Abort
                        // the whole fast path for THIS call instead and
                        // let it fall through to the full rebuild below,
                        // which tears down and rebuilds every clip from
                        // `clips` regardless of whatever partial state
                        // this loop left GES in - self-healing by
                        // construction, no special-case recovery needed.
                        qWarning() << "setClips: [fast path] in-place timing update REFUSED by GES for clipId"
                                   << cid << "- aborting fast path for this call, falling back to full rebuild";
                        anyMutationRefused = true;
                        continue;
                    }

                    // Same small-shortfall recovery as addClipToGES(): if
                    // GES still ended up with a shorter duration than
                    // requested (its own max-duration, derived from the
                    // asset's discovered length, refused the full set
                    // above), try to recover it before falling back to
                    // the visible clamp.
                    GstClockTime actualDuration = ges_timeline_element_get_duration(elem);
                    double actualDurationSec = (double)actualDuration / GST_SECOND;
                    double shortfall = requestedNewDuration - actualDurationSec;
                    if (shortfall > 0.001) {
                        if (shortfall <= 0.5) {
                            ges_timeline_element_set_max_duration(elem, newMediaEnd);
                            ges_timeline_element_set_duration(elem, newSpan.duration);
                            actualDuration = ges_timeline_element_get_duration(elem);
                            actualDurationSec = (double)actualDuration / GST_SECOND;
                            shortfall = requestedNewDuration - actualDurationSec;
                        }
                        if (shortfall > 0.001) {
                            emit clipDurationClamped(clipId, actualDurationSec);
                        }
                    }
                    newDuration = actualDurationSec;

                    applied["startTime"] = newStart;
                    applied["durationSeconds"] = newDuration;
                    applied["sourceOffset"] = newInPoint;
                }

                if (anyMutationRefused) {
                    // At least one in-place update was refused above -
                    // GES and m_appliedClips may now disagree about some
                    // clip's position (the refused one definitely still
                    // has its OLD position in GES, correctly left
                    // un-advanced in m_appliedClips). Don't attempt
                    // additions on top of this uncertain state, and
                    // don't claim the fast path - fall through to the
                    // full rebuild below, which tears down and rebuilds
                    // every clip fresh from `clips` and so corrects
                    // everything regardless of this loop's partial
                    // effects.
                    qDebug() << "setClips: [fast path] aborted due to a refused timing update -"
                             << "falling through to full rebuild";
                } else {
                tAddStart = perfTimer.elapsed();
                for (const QVariant &clipVar : addedClipVars) {
                    addClipToGES(clipVar.toMap(), fastPathMaxDuration);
                }
                // Clips untouched by this delta still contribute to the
                // total duration - fold them in too (addClipToGES only
                // ever grows fastPathMaxDuration from the clips it adds).
                for (auto it = m_appliedClips.constBegin(); it != m_appliedClips.constEnd(); ++it) {
                    double s = it.value().value("startTime").toDouble();
                    double d = it.value().value("durationSeconds").toDouble();
                    qint64 endMs = (qint64)((s + d) * 1000.0);
                    if (endMs > fastPathMaxDuration) fastPathMaxDuration = endMs;
                }
                tookIncrementalFastPath = true;

                logTransitionClips("AFTER this delta");

                // Same consistency audit as the full-rebuild path (see
                // its comment below) - run it here too so a Step 2/3/4-
                // specific bookkeeping bug surfaces immediately rather
                // than only on some later full rebuild.
                int realNonTransitionClips = 0;
                for (GESLayer *layer : m_layers.values()) {
                    GList *layerClips = ges_layer_get_clips(layer);
                    for (GList *l = layerClips; l != NULL; l = l->next) {
                        if (!GES_IS_TRANSITION_CLIP(l->data)) realNonTransitionClips++;
                    }
                    g_list_free_full(layerClips, gst_object_unref);
                }
                if (realNonTransitionClips != m_clipObjects.size()) {
                    qWarning() << "setClips: [fast path] clip-object audit MISMATCH - real non-transition clips:"
                               << realNonTransitionClips << "vs m_clipObjects:" << m_clipObjects.size();
                }
                } // end else (!anyMutationRefused)
            }
        }
    }

    qint64 maxDuration = 0;

    if (tookIncrementalFastPath) ++m_fastPathUpdates;
    else ++m_fullRebuilds;
    if (!tookIncrementalFastPath) {
    // Flagged for the entire full teardown+rebuild below, so QML can show
    // a "switching..." indicator and block play/seek instead of letting
    // the user interact with - or glance at - a torn-down/partially-
    // rebuilt timeline. Every exit from this block (both the early
    // "no layers" return right below and the normal end-of-function path)
    // must clear it again.
    if (!m_reloadingAssets) {
        m_reloadingAssets = true;
        emit reloadingAssetsChanged();
    }
    startPrerollWatchdog();
    // Keep the current picture on the monitor until the rebuilt timeline
    // shows its frame at the playhead (the quiesce below clears the sink, and
    // the re-preroll first shows the timeline's start). Only for an edit of
    // the timeline already shown (same canvas, not a project load / empty list).
    if (m_hasAppliedClips && canvasUnchanged && !clips.isEmpty()) holdFrame();

    // Quiesce before tearing down a timeline that has transitions, if the
    // pipeline is sitting PAUSED. Disposing a GESTransitionClip releases the
    // request pads on the transition's own mixer synchronously on this
    // thread (ges_video_transition_dispose -> _release_pad -> gst_pad_set_
    // active), but clip removal is only applied to the nlecomposition at the
    // next commit - so while PAUSED/prerolled the transition is still live:
    // its input streaming threads sit parked inside the mixer's aggregator
    // pad holding the pad's stream lock, and set_active blocks on that lock
    // forever (main thread frozen, 0% CPU). Reproduced deterministically by
    // parking inside a crossfade overlap and calling reloadAssets(), in both
    // GL and CPU timeline mode; parking outside any overlap never hangs.
    // READY (not NULL - that would throw away the decoder/GL sink state)
    // deactivates the streaming pads and wakes those waits; nle keeps its
    // task alive in READY so the commit below still completes, and
    // onCommitCompleted's dormant branch brings it back to PAUSED, after
    // which the m_nextSeek set below restores the position.
    // The same for another canvas (frame size / fps: a switch to a timeline
    // with its own profile): changing the caps under the prerolled sources of
    // a PAUSED pipeline made one of them fail with not-negotiated, and the
    // seek after the commit then never completed (preview stuck for 3 s).
    if (m_pipeline && !m_playing) {
        const bool canvasChange = m_hasAppliedClips && !canvasUnchanged && hasLiveClips();
        GstState curState = GST_STATE_NULL, pendState = GST_STATE_VOID_PENDING;
        gst_element_get_state(GST_ELEMENT(m_pipeline), &curState, &pendState, 0);
        bool hasTransition = false;     // or a nested timeline, which has mixers and transitions of its own
        for (const QVariantMap &a : m_appliedClips)
            if (a.value("clipKind") == QLatin1String("timeline")) hasTransition = true;
        for (GESLayer *layer : m_layers.values()) {
            GList *layerClips = ges_layer_get_clips(layer);
            for (GList *l = layerClips; l && !hasTransition; l = l->next)
                if (GES_IS_TRANSITION_CLIP(l->data)) hasTransition = true;
            g_list_free_full(layerClips, gst_object_unref);
            if (hasTransition) break;
        }
        if ((hasTransition || canvasChange) && curState == GST_STATE_PAUSED && pendState == GST_STATE_VOID_PENDING) {
            qDebug() << "setClips: quiesce - PAUSED -> READY before teardown"
                     << (hasTransition ? "(transitions present)" : "(canvas changed)");
            removeAsyncTimeout();
            drInvalidate();
            GstStateChangeReturn qret = gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_READY);
            if (qret == GST_STATE_CHANGE_FAILURE) {
                qWarning() << "setClips: quiesce to READY failed - tearing down live (may hang)";
            } else {
                m_restoreAfterQuiesce = true;
                abandonInFlightCommitAfterReady("setClips quiesce");
            }
        } else if (hasTransition) {
            qWarning() << "setClips: transitions present but pipeline state is" << curState
                       << "pending" << pendState << "- not quiescing";
        }
    }

    // Dinamikus layer kezelés: összegyűjtjük az összes trackId-t a klipekből
    QStringList neededTrackIds;
    for (const QVariant &clipVar : clips) {
        QString trackId = clipVar.toMap()["trackId"].toString();
        if (!trackId.isEmpty() && !neededTrackIds.contains(trackId))
            neededTrackIds.append(trackId);
    }
    // Ha nincsenek klipek, megtartjuk a meglévő layereket
    if (!neededTrackIds.isEmpty())
        ensureLayers(neededTrackIds);

    if (m_layers.isEmpty()) {
        qDebug() << "setClips: No layers - emitting timelineReady anyway";
        m_resumePlayAfterDecoderChange = false;
        m_playRequestedAfterCommit = false;
        m_reloadingAssets = false;
        emit reloadingAssetsChanged();
        emit timelineReady();
        emit previewReady();
        return;
    }

    // Beállítások betöltése
    const CanvasSpec canvas = canvasFor(clips);
    const int width = canvas.width, height = canvas.height;
    const int fpsN = canvas.fpsN, fpsD = canvas.fpsD;

    if (fpsN > 0) m_frameDurationMs = 1000.0 * fpsD / fpsN;

    // Track beállítások
    GList *tracks = ges_timeline_get_tracks(m_timeline);
    for (GList *tmp = tracks; tmp; tmp = tmp->next) {
        GESTrack *track = GES_TRACK(tmp->data);
        if (track->type == GES_TRACK_TYPE_VIDEO) {
            // RGBA canvas in both modes, exactly the render's (RenderEngine.cpp).
            GstCaps *caps = ClipBuilder::canvasCaps(width, height, fpsN, fpsD, m_glMode);
            ges_track_set_restriction_caps(track, caps);
            gst_caps_unref(caps);
        }
    }
    g_list_free_full(tracks, gst_object_unref);

    // Meglévő klipek törlése minden layer-ből
    tTeardownStart = perfTimer.elapsed();
    qDebug() << "setClips: starting teardown of" << m_layers.size() << "layers";
    const quint64 retainedBeforeTeardown = m_retainedTotal;
    for (GESLayer *layer : m_layers.values()) {
        GList *currentClips = ges_layer_get_clips(layer);
        guint numCurrentClips = g_list_length(currentClips);
        qDebug() << "setClips: teardown - layer has" << numCurrentClips << "clips, removing...";
        if (numCurrentClips > 0) {
            for (GList *l = currentClips; l != NULL; l = l->next) {
                removeClipFromLayer(layer, GES_CLIP(l->data));
            }
        }
        g_list_free_full(currentClips, gst_object_unref);
        qDebug() << "setClips: teardown - layer cleared";
    }
    qDebug() << "setClips: teardown of all layers done";
    if (m_retainSources)
        qDebug() << "RETAIN: holding" << m_retainedSources.size() << "GES sources (+"
                 << (m_retainedTotal - retainedBeforeTeardown) << "this teardown)";

    // Every cached clip record below referred to a clip that the teardown
    // loop above just destroyed (every layer was just fully cleared) -
    // drop them together rather than one at a time. Rebuilt fully in the
    // add loop below; this is still a full rebuild every call, same as
    // today (Stage 4/5 prep, Step 1 - bookkeeping only, no new fast path).
    m_clipObjects.clear();
    m_appliedClips.clear();

    tAddStart = perfTimer.elapsed();

    qDebug() << "setClips: entering add loop for" << clips.size() << "clips";
    // Klipek hozzáadása
    for (const QVariant &clipVar : clips) {
        qDebug() << "setClips: add loop - processing clip" << clipVar.toMap().value("clipId").toString();
        addClipToGES(clipVar.toMap(), maxDuration);
    }

    // Consistency audit (Stage 4/5 prep, Step 1) - purely diagnostic, no
    // behavior depends on this. Every layer is still being fully rebuilt
    // every call right now, so m_clipObjects.size() must equal the real
    // non-transition clip count across all layers; a mismatch here would
    // mean the bookkeeping above has a bug BEFORE any future incremental
    // fast path ever gets to rely on it. Auto-created transition clips
    // (GES_IS_TRANSITION_CLIP()) are GES's own and were never recorded in
    // m_clipObjects, so they must be excluded from the real count too.
    {
        int realNonTransitionClips = 0;
        for (GESLayer *layer : m_layers.values()) {
            GList *layerClips = ges_layer_get_clips(layer);
            for (GList *l = layerClips; l != NULL; l = l->next) {
                if (!GES_IS_TRANSITION_CLIP(l->data)) realNonTransitionClips++;
            }
            g_list_free_full(layerClips, gst_object_unref);
        }
        if (realNonTransitionClips != m_clipObjects.size()) {
            qWarning() << "setClips: clip-object audit MISMATCH - real non-transition clips:"
                       << realNonTransitionClips << "vs m_clipObjects:" << m_clipObjects.size();
        }
    }

    // AUTO-TRANSITION: GES automatikusan létrehozza a transition klipeket
    // az átfedő klipek között - de alapértelmezetten mindig crossfade
    // típussal. Ha egy klip transitionType mezője ettől eltérő GES
    // nick-et hordoz (pl. Kdenlive luma wipe importból, lásd
    // KdenliveImporter.cpp gesWipeNickForLumaResource()), itt állítjuk át
    // a már létrehozott auto-transition klip "vtype" property-jét - ez
    // EGYETLEN g_object_set hívással a transition asset-jét is cseréli
    // (GES 1.24 ges_transition_clip_update_vtype_internal() ellenőrizve),
    // nincs szükség külön asset-keresésre/beállításra.
    ClipBuilder::applyTransitions(m_layers, ClipBuilder::fromList(clips));

    } // end if (!tookIncrementalFastPath) - full teardown+rebuild path

    m_totalDuration = tookIncrementalFastPath ? fastPathMaxDuration : maxDuration;
    emit totalDurationChanged();

    // Record what's actually being applied now, for the no-op
    // short-circuit above on the NEXT call.
    m_lastAppliedClips = clips;
    m_hasAppliedClips = true;
    {
        const CanvasSpec newCanvas = canvasFor(clips);
        const bool sizeChanged = (newCanvas.width != m_builtCanvas.width
                                  || newCanvas.height != m_builtCanvas.height);
        m_builtCanvas = newCanvas;
        if (sizeChanged)
            emit canvasSizeChanged();
    }

    qDebug() << "setClips: Total duration:" << m_totalDuration << "ms, connecting commited signal";

    // A "commited" signal-ra iratkozunk fel
    if (m_commitedSignalId == 0) {
        m_commitedSignalId = g_signal_connect(m_timeline, "commited",
                                               G_CALLBACK(onTimelineCommited), this);
        qDebug() << "setClips: Connected to commited signal, id:" << m_commitedSignalId;
    }

    // Re-assert per-track hide/mute. Clips (and sometimes whole layers)
    // were just torn down and rebuilt above, and the incremental fast
    // path doesn't go through ensureLayers() at all - rather than rely on
    // GES carrying a layer's active-for-track flag across that, just push
    // the authoritative state again. It rides along on the commit below.
    reapplyAllTrackActivations();
    reapplyAllTrackVolumes();
    reapplyAllTrackPans();

    m_commitPending = true;

    // Pitivi pattern: mentjük az aktuális pozíciót a seek-hez
    m_nextSeek = m_position;
    m_nextSeekFast = false;      // the last one may have been a scrub drag
    m_nextSeekScrub = false;

    // Pitivi pattern: Számoljuk meg a klipeket (was_empty check)
    guint numClips = 0;
    for (GESLayer *layer : m_layers.values()) {
        GList *clipList = ges_layer_get_clips(layer);
        numClips += g_list_length(clipList);
        g_list_free_full(clipList, gst_object_unref);
    }
    bool isEmpty = (numClips == 0);

    // Pitivi pattern: Ha busy és nem üres a timeline, elhalasztjuk a commit-ot
    tCommitCallStart = perfTimer.elapsed();
    if (isBusyAsync() && !m_wasEmpty && !isEmpty) {
        qDebug() << "setClips: Pipeline busy, deferring commit";
        m_commitWanted = true;
        m_wasEmpty = false;
    } else {
        GlDisplay::prefer(m_glSinkElement);
        qDebug() << "setClips: Calling ges_timeline_commit...";
        addAsyncTimeout("setClips commit", 5);
        const bool commitResult = issueCommit(CommitKind::Full, "setClips");
        m_wasEmpty = isEmpty;

        // ges_timeline_commit() effectively always returns TRUE once tracks
        // exist (nle_composition_commit_func always returns TRUE), so there
        // is no "nothing to commit" shortcut here any more; if "commited"
        // really never comes, the commit watchdog ends the in-flight state.
        if (!commitResult)
            qDebug() << "setClips: issueCommit returned false (watchdog covers a missing commited)";
    }
    tCommitCallEnd = perfTimer.elapsed();

    // Perf instrumentation (Stage 4/5 prep) - note this measures only the
    // SYNCHRONOUS cost of this call (teardown + rebuild + the
    // ges_timeline_commit() call itself returning); the actual commit
    // apply happens asynchronously on the streaming thread and finishes
    // later in onCommitCompleted(), which is not included here.
    qDebug() << "setClips perf:" << clips.size() << "clips -"
             << "teardown:" << (tAddStart - tTeardownStart) << "ms,"
             << "rebuild:" << (tCommitCallStart - tAddStart) << "ms,"
             << "commit call:" << (tCommitCallEnd - tCommitCallStart) << "ms,"
             << "total:" << tCommitCallEnd << "ms";
}

void TimelineEngine::play() {
    if (!m_pipeline) return;
    releaseHeldFrame("play");
    if (!videoOutputReady()) {
        // Remember the request - onCommitCompleted() and setGLVideoItem()
        // both honour this flag once video output actually becomes
        // available, same pattern already used for a commit-pending
        // play(). (The native-window path's setWindowId() does not
        // consume it directly - a window normally arrives well before any
        // play() attempt, so this mainly matters for the GL path, where
        // the item can genuinely still be missing.)
        m_playRequestedAfterCommit = true;
        return;
    }

    // Nothing to play on an empty composition - without this, the
    // dead-reckoned playhead would advance indefinitely (m_totalDuration
    // is 0, so none of onPositionTimer's duration clamps engage) despite
    // nothing actually being rendered.
    if (m_totalDuration <= 0) {
        qDebug() << "play(): timeline is empty (totalDuration <= 0), nothing to play";
        return;
    }

    if (m_commitPending || m_hasPendingClips) {
        qDebug() << "play(): commit pending, will resume once it completes";
        m_playRequestedAfterCommit = true;
        return;
    }
    m_playRequestedAfterCommit = false;
    m_resumePlayAfterRescale = false;
    if (m_scrub) m_scrub->disarm();   // no scrub grain over the start of playback

    GstState current;
    gst_element_get_state(GST_ELEMENT(m_pipeline), &current, NULL, 0);

    qDebug() << "play(): Current pipeline state:" << current << "position:" << m_position;

    if (current == GST_STATE_NULL) {
        qDebug() << "play(): Pipeline is NULL, setting to PAUSED first";
        gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_PAUSED);
        gst_element_get_state(GST_ELEMENT(m_pipeline), &current, NULL, 1 * GST_SECOND);
    }

    qDebug() << "play(): Setting pipeline to PLAYING";
    GlDisplay::prefer(m_glSinkElement);
    m_lateWordsFrom->store(g_get_monotonic_time() + kStartGraceUs);
    GstStateChangeReturn ret = gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_PLAYING);
    // GES has just set the size of this queue to 2 seconds (ges-pipeline.c, on the way to PLAYING).
    if (GstElement *queue = gst_bin_get_by_name(GST_BIN(m_pipeline), "vqueue")) {
        const uint n = uint(pictureBuffer(m_builtCanvas.width, m_builtCanvas.height, pictureBufferMb()));
        g_object_set(queue, "max-size-buffers", n, nullptr);
        gst_object_unref(queue);
    }
    if (ret == GST_STATE_CHANGE_FAILURE) {
        qCritical() << "Failed to start playback";
        return;
    }

    m_playing = true;
    m_pausedAt = -1;
    drResetAnchor(m_position);
    connectFrameTicks();
    m_positionTimer->start();
    emit playingChanged();
    qDebug() << "play(): Playback started successfully";
}

int TimelineEngine::pictureBufferMb()
{
    bool ok = false;
    const int mb = QSettings().value(QStringLiteral("playback/pictureBufferMb"), PictureBuffers::kSinkMb).toInt(&ok);
    return ok && mb >= 0 ? mb : PictureBuffers::kSinkMb;
}

int TimelineEngine::pictureBuffer(int width, int height, int mb)
{
    return mb == 0 ? 0 : int(PictureBuffers::count(width, height, qint64(mb) * 1024 * 1024));
}

int TimelineEngine::glContextsForTests() const
{
    return m_pipeline ? GlDisplay::contextsIn(GST_ELEMENT(m_pipeline)) : 0;
}

int TimelineEngine::pictureBufferInUseForTests() const
{
    guint n = 0;
    GstElement *queue = m_pipeline ? gst_bin_get_by_name(GST_BIN(m_pipeline), "vqueue") : nullptr;
    if (!queue) return -1;
    g_object_get(queue, "max-size-buffers", &n, nullptr);
    gst_object_unref(queue);
    return int(n);
}

void TimelineEngine::pause() {
    if (!m_pipeline) return;
    qDebug() << "pause(): Pausing playback at position:" << m_position;
    m_resumePlayAfterRescale = false;
    if (!videoOutputReady()) {
        // No video output yet (GL item not installed / no native window).
        // Taking the pipeline to PAUSED now would make GES/playsink
        // autoplug its own video sink in a window of its own (a stray
        // "OpenGL Renderer" toplevel). Only update the engine's own state;
        // wakeUpForVideoOutput() brings the pipeline up once the output exists.
        qDebug() << "pause(): video output not ready - not touching the pipeline state";
        m_playing = false;
        m_positionTimer->stop();
        drInvalidate();
        emit playingChanged();
        return;
    }
    GstStateChangeReturn ret = gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_PAUSED);
    m_playing = false;
    m_positionTimer->stop();
    drInvalidate();
    // Ha a state-change async, jelezzük hogy ASYNC_DONE várható.
    // Ezzel a seek() tudni fogja, hogy isBusyAsync() és defer-eli magát,
    // így a pause ASYNC_DONE nem írja felül a seek célpozícióját.
    // Before playingChanged(): what listens to that may re-render the held
    // frame with a seek to position(), and that has to wait for the frame the
    // sinks stop on (settlePausedPosition()), or the picture steps back.
    if (ret == GST_STATE_CHANGE_ASYNC && hasLiveClips()) {
        addAsyncTimeout("pause", 2);
        m_pausedAt = m_position;
    }
    emit playingChanged();
}

// The playhead runs by the clock while playing, a frame or two beside the
// picture. When the sinks have stopped it goes onto the frame that is seen;
// so does a seek that only wanted to render the held frame again.
void TimelineEngine::settlePausedPosition()
{
    const qint64 from = m_pausedAt;
    m_pausedAt = -1;
    if (from < 0 || m_playing || m_position != from || (m_nextSeek >= 0 && m_nextSeek != from)) return;   // moved meanwhile
    const qint64 pts = lastCanvasPtsNs();
    if (pts < 0) return;
    const qint64 shown = (pts + GST_MSECOND - 1) / GST_MSECOND;
    if (qAbs(shown - from) > DR_SEEK_THRESHOLD_MS) return;   // not a frame of this playback
    qDebug() << "pause(): the picture stopped at" << shown << "ms, the playhead was at" << from;
    if (m_nextSeek >= 0) m_nextSeek = shown;
    m_position = shown;
    emit positionChanged();
}

bool TimelineEngine::hasLiveClips() const {
    for (GESLayer *layer : m_layers) {
        GList *clips = ges_layer_get_clips(layer);
        const bool any = clips != nullptr;
        g_list_free_full(clips, gst_object_unref);
        if (any) return true;
    }
    return false;
}

void TimelineEngine::stop() {
    qDebug() << "stop(): Stopping and seeking to 0";
    pause();
    seek(0);
}

void TimelineEngine::seek(qint64 positionMs, bool fast) {
    // seekSerial counts playhead MOVES (preview_frame: "the user moved it
    // meanwhile"). A seek to where the playhead already is only re-renders the
    // held frame (QML refresh helpers do that after a control change), and the
    // engine's own refresh seeks below go through seekImpl() directly: none of
    // them is a move.
    if (positionMs != m_position) ++m_seekSerial;
    seekImpl(positionMs, fast, false);
}

void TimelineEngine::stepSeek(qint64 positionMs) {
    ++m_seekSerial;
    seekImpl(positionMs, false, true);
}

bool TimelineEngine::sendSeek(qint64 positionMs, GstSeekFlags flags, bool scrub)
{
    // The event gst_element_seek_simple() builds (gstutils.c: rate 1.0, start
    // SET, stop SET to GST_CLOCK_TIME_NONE), created here to know its seqnum:
    // the end of this seek (ASYNC_DONE) and the scrub tap's segment carry it.
    // Armed BEFORE sending: the probe can see the segment before
    // send_event returns.
    GstEvent *ev = gst_event_new_seek(1.0, GST_FORMAT_TIME, flags,
                                      GST_SEEK_TYPE_SET, positionMs * GST_MSECOND,
                                      GST_SEEK_TYPE_SET, GST_CLOCK_TIME_NONE);
    m_sentSeek = gst_event_get_seqnum(ev);
    if (scrub && m_scrub) m_scrub->arm(m_sentSeek);
    if (gst_element_send_event(GST_ELEMENT(m_pipeline), ev)) return true;   // takes ev
    m_sentSeek = GST_SEQNUM_INVALID;
    if (scrub && m_scrub) m_scrub->disarm();
    return false;
}

// After an ASYNC_DONE that came too early (one sink was on the new seek, the
// other still on the old one) GStreamer may send no second one. So its end is
// looked up on the sinks until it is there; the seek's watchdog bounds this.
void TimelineEngine::awaitSeekOnSinks(guint32 seek)
{
    QTimer::singleShot(10, this, [this, seek]() {
        if (!m_pipeline || !m_isSeeking || m_sentSeek != seek) return;   // ended or given up
        GstState cur = GST_STATE_NULL, pend = GST_STATE_VOID_PENDING;
        const GstStateChangeReturn ret = gst_element_get_state(GST_ELEMENT(m_pipeline), &cur, &pend, 0);
        if (ret == GST_STATE_CHANGE_SUCCESS && cur >= GST_STATE_PAUSED && pend == GST_STATE_VOID_PENDING
            && prerolledSeek(GST_OBJECT(m_pipeline)) == seek) {
            qDebug() << "seek" << seek << "is on every sink - its ASYNC_DONE had come too early";
            gst_element_post_message(GST_ELEMENT(m_pipeline),
                                     gst_message_new_async_done(GST_OBJECT(m_pipeline), GST_CLOCK_TIME_NONE));
            return;
        }
        awaitSeekOnSinks(seek);
    });
}

void TimelineEngine::seekImpl(qint64 positionMs, bool fast, bool scrub, bool queuedReplay) {
    if (!m_pipeline) return;
    GlDisplay::prefer(m_glSinkElement);
    // Any seek that is not a (still eligible) frame step cancels a pending
    // or half-collected scrub grain.
    if (scrub && (m_playing || fast
                  || !QSettings().value("audio/scrubOnStep", true).toBool()))
        scrub = false;
    if (!scrub && m_scrub) m_scrub->disarm();

    // Clamp to valid range. The upper bound is one frame before the
    // timeline's end, not the end itself - you can never display a
    // frame that begins AT or AFTER the last frame's start, so this
    // can only ever land on the same final frame the caller meant,
    // never a different one. This also keeps a seek strictly off the
    // exact boundary where a clip's declared duration can exceed what
    // its demuxer can actually preroll a frame for (see TODO.txt's
    // mpegpsdemux dead-zone notes) - derived from the project's own
    // frame rate, not a guessed margin.
    if (positionMs < 0) positionMs = 0;
    if (m_totalDuration > 0) {
        qint64 maxSeekMs = m_totalDuration - (qint64)std::ceil(m_frameDurationMs);
        if (maxSeekMs < 0) maxSeekMs = 0;
        if (positionMs > maxSeekMs) positionMs = maxSeekMs;
    }

    // A step that does not move the playhead (already at 0 / the last frame)
    // is silent instead of replaying the same grain.
    // (Not for a queued step being replayed from ASYNC_DONE: its m_position
    // was already set to the target when it was queued.)
    if (scrub && !queuedReplay && positionMs == m_position) scrub = false;

    qDebug() << "seek(): target:" << positionMs << "ms, current:" << m_position
             << "isBusyAsync:" << isBusyAsync() << "fast:" << fast;

    // A felhasználói seek AZONNAL "ground truth" → pozíció és anchor reset ELŐRE
    m_position = positionMs;
    drResetAnchor(positionMs);
    m_drLastPipelinePos = -1;      // Stall detekció invalidálás
    m_isSeeking = true;            // Pipeline query tiltás ASYNC_DONE-ig
    m_skipSmoothingTicks = 0;      // ASYNC_DONE fogja beállítani
    emit positionChanged();

    if (!hasLiveClips()) {
        // Nothing to seek in and no ASYNC_DONE to wait for (hasLiveClips()):
        // only the playhead moves. The clip list that comes next takes the
        // position from m_position; its first preroll must not report 0.
        qDebug() << "seek(): timeline is empty - only the playhead moves";
        m_isSeeking = false;
        m_nextSeek = -1;
        m_nextSeekScrub = false;
        if (positionMs > 0) m_restoreAfterQuiesce = true;
        return;
    }

    GstState state;
    gst_element_get_state(GST_ELEMENT(m_pipeline), &state, NULL, 0);

    // Pitivi pattern: Ha busy VAGY state < PAUSED, halasztjuk el a GStreamer seek-et.
    // Commit guard: no flush seek while a commit is in flight (a seek's NLE
    // stack update would supersede the commit's restart and drop its
    // "commited"); the newest queued seek runs after the commit lands.
    if (isBusyAsync() || m_commitInFlight || state < GST_STATE_PAUSED) {
        if (m_commitInFlight && !isBusyAsync() && state >= GST_STATE_PAUSED)
            qDebug() << "seek(): commit #" << m_commitsIssued << "in flight - queuing";
        else
            qDebug() << "seek(): Pipeline busy or not ready, queuing GStreamer seek";
        m_nextSeek = positionMs;
        m_nextSeekFast = fast;
        m_nextSeekScrub = scrub;   // a newer queued seek replaces (and silences) an older one

        if (state < GST_STATE_PAUSED && !videoOutputReady()) {
            // No video output yet (GL item not installed / no native
            // window): waking the pipeline now would make GES/playsink
            // autoplug a fallback video sink in a window of its own. Leave
            // it parked; wakeUpForVideoOutput() seeks to m_position once
            // the output exists.
            qDebug() << "seek(): video output not ready - keeping the pipeline parked";
            m_isSeeking = false;
            return;
        }
        if (state < GST_STATE_PAUSED) {
            addAsyncTimeout("seek: waking up pipeline", 5);
            GstStateChangeReturn ret = gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_PAUSED);
            if (ret == GST_STATE_CHANGE_FAILURE) {
                qWarning() << "seek: Failed to change state to PAUSED";
                removeAsyncTimeout();
                m_nextSeek = -1;
            }
        }
        return;
    }

    // Közvetlen seek végrehajtás
    m_nextSeek = -1;
    m_nextSeekScrub = false;
    // SNAP_BEFORE (not SNAP_NEAREST) for fast/scrub seeks: a clip's
    // placed duration can extend slightly past the last actually
    // decodable position of its source media (confirmed live - some
    // proxy files report/claim more duration than they can really
    // preroll a frame for, by anywhere from ~0.1s to 65s depending on
    // the file). SNAP_NEAREST can round FORWARD into that dead zone,
    // where preroll never completes and ASYNC_DONE never arrives;
    // SNAP_BEFORE only ever rounds backward, into media already known
    // to be decodable.
    GstSeekFlags flags = fast
        ? (GstSeekFlags)(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT | GST_SEEK_FLAG_SNAP_BEFORE)
        : (GstSeekFlags)(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE);

    const bool sent = sendSeek(positionMs, flags, scrub);
    if (!sent && gst_element_get_state(GST_ELEMENT(m_pipeline), nullptr, nullptr, 0) == GST_STATE_CHANGE_ASYNC) {
        // Refused because the seek before it, given up by its (short)
        // watchdog, was only slow and is still running: this one waits for
        // that end instead of being lost.
        qDebug() << "seek(): the previous one is still running - queuing" << positionMs;
        m_nextSeek = positionMs;
        m_nextSeekFast = fast;
        m_nextSeekScrub = scrub;
        addAsyncTimeout("seek: waiting for the previous one", 3);
    } else if (!sent) {
        ++m_seekFailures;
        qWarning() << "Seek failed to position" << positionMs << "ms";
        // The seek never actually started, so no ASYNC_DONE will ever
        // arrive to clear m_isSeeking - without this, onPositionTimer's
        // "m_isSeeking" gate would freeze the playhead for the rest of
        // the session. drInvalidate() also clears the DR anchor so the
        // next position tick re-bootstraps from the pipeline's real
        // (unchanged) position instead of the failed seek target.
        drInvalidate();
    } else {
        // A scrub (fast) seek landing in a dead zone (see above) still
        // never gets ASYNC_DONE even with SNAP_BEFORE if the target
        // itself sits past the last decodable frame - SNAP_BEFORE only
        // protects against rounding INTO one, not a target that's
        // already there. A much shorter watchdog bounds how long a
        // single stuck scrub tick can freeze the UI (measured p99
        // real-world seek latency is ~133ms; 3s was tuned for the
        // rarer, legitimately-slower non-scrub seeks).
        if (fast) addAsyncTimeoutMs("seek", 300);
        else addAsyncTimeout("seek", 3);
        qDebug() << "seek(): GStreamer seek successful to" << positionMs << "ms";
    }
}

// The playhead has to be moved once for every frame the window draws, right
// before drawing it. A free-running timer beats against the display: with 10 ms
// ticks on a 52 Hz screen a frame shows one, two or three steps, which is seen
// as the playhead speeding up and slowing down.
void TimelineEngine::connectFrameTicks() {
    QQuickWindow *window = m_glVideoItem ? m_glVideoItem->window() : nullptr;
    if (window == m_tickWindow) return;
    if (m_tickWindow) disconnect(m_tickWindow, &QQuickWindow::afterAnimating, this, nullptr);
    m_tickWindow = window;
    if (!window) return;
    connect(window, &QQuickWindow::afterAnimating, this, [this]() {
        if (!m_playing) return;
        m_lastFrameTickMs = drClockMs();
        updatePlayPosition();
    });
}

void TimelineEngine::onPositionTimer() {
    // Only while the window draws nothing (minimised, hidden, stalled).
    if (drClockMs() - m_lastFrameTickMs < 60.0) return;
    updatePlayPosition();
}

void TimelineEngine::updatePlayPosition() {
    if (!m_pipeline || !m_playing) return;

    // === SEEKING: pipeline stale adatot jelenthet, TILOS lekérdezni ===
    // A playhead a seek célpozíciónál marad (m_position-t a seek() már beállította).
    // NE léptessük DR-rel, mert a pipeline még nem játszik — ha DR-rel
    // léptetjük, ASYNC_DONE után a pipeline tényleges pozíciója elmarad
    // a DR-től és "large jump" reset-et okoz (látható visszaugrás).
    if (m_isSeeking) {
        // Nem kell semmit sem csinálni: m_position már a célpozíción van,
        // a QML ezt már megkapta a seek()-ben emitált positionChanged()-ből.
        return;
    }

    // === ASYNC BUSY (nem seek): pure dead reckoning ===
    if (isBusyAsync()) {
        if (m_drActive) {
            double expected = drExpectedPosition();
            if (m_totalDuration > 0 && expected > m_totalDuration) expected = m_totalDuration;
            if (expected >= 0) {
                m_position = qRound64(expected);
                emit positionChanged();
            }
        }
        return;
    }

    // === Pipeline pozíció lekérdezés ===
    gint64 pos = 0;
    if (!gst_element_query_position(GST_ELEMENT(m_pipeline), GST_FORMAT_TIME, &pos)) {
        // Query sikertelen: dead reckoning fallback
        if (m_drActive) {
            double expected = drExpectedPosition();
            if (m_totalDuration > 0 && expected > m_totalDuration) expected = m_totalDuration;
            if (expected >= 0) {
                m_position = qRound64(expected);
                emit positionChanged();
            }
        }
        return;
    }

    qint64 pipelineMs = pos / GST_MSECOND;
    if (pipelineMs < 0) return;

    // === SMOOTHING BYPASS: seek után pipeline 1:1 követés, nincs blend/DR ===
    if (m_skipSmoothingTicks > 0) {
        m_skipSmoothingTicks--;
        drResetAnchor(pipelineMs);
        m_drLastPipelinePos = pipelineMs;
        m_position = pipelineMs;
        emit positionChanged();
        return;
    }

    // === Bootstrap: első érvényes query indítja a DR-t ===
    if (!m_drActive) {
        drResetAnchor(pipelineMs);
        m_drLastPipelinePos = pipelineMs;
        m_position = pipelineMs;
        emit positionChanged();
        return;
    }

    double expected = drExpectedPosition();

    // === Stall detekció (ELSŐ!): pipeline PONTOSAN ugyanazt jelenti mint előzőleg ===
    // Ezt a large-jump ellenőrzés ELŐTT kell vizsgálni, mert stall esetén
    // a DR-expected messzire eltávolodhat a stalled pipeline pozíciótól,
    // de ez NEM valódi ugrás — csak lassú pipeline (pl. seek utáni dekódolás).
    bool isStall = (m_drLastPipelinePos >= 0 && pipelineMs == m_drLastPipelinePos);

    // === Nagy ugrás: CSAK ha a pipeline NEM stallt és AKTÍVAN új pozíciót jelent ===
    // Stall esetén a DR-eltérés természetes (pipeline lemaradt), nem valódi ugrás.
    if (!isStall && qAbs(double(pipelineMs) - expected) > DR_SEEK_THRESHOLD_MS) {
        qDebug() << "POS_DR: Large jump (seek/loop), resetting. pipeline:" << pipelineMs
                 << "expected:" << expected << "diff:" << (pipelineMs - expected);
        drResetAnchor(pipelineMs);
        m_drLastPipelinePos = pipelineMs;
        m_position = pipelineMs;
        emit positionChanged();
        return;
    }

    double newPos = expected;

    if (isStall) {
        // The pipeline is not moving (NLE reconfiguration, slow decoding): go
        // on by the clock, but not far ahead of it.
        newPos = qMin(expected, double(pipelineMs) + MAX_LEAD_MS);
    } else {
        // The clock sets the pace; the pipeline only bends it a little, in
        // both directions, so a correction is a slightly different speed and
        // never a jump. The limit is on the speed, not on the step, so the
        // result does not depend on how often we get here.
        const double dt = qMax(0.0, drClockMs() - m_drAnchorTimeMs);
        const double error = pipelineMs - expected;
        const double maxStep = dt * (qAbs(error) > 100.0 ? 0.2 : 0.03);
        newPos += qBound(-maxStep, error * dt / 1000.0, maxStep);
        newPos = qMin(newPos, double(pipelineMs) + MAX_LEAD_MS);
    }
    // Never backwards
    newPos = qMax(newPos, m_drAnchorPos);

    // Clamp
    if (m_totalDuration > 0 && newPos > m_totalDuration) {
        newPos = m_totalDuration;
    }

    // Anchor frissítés a simított pozícióra (DR követi a blend-et)
    drResetAnchor(newPos);
    m_drLastPipelinePos = pipelineMs;
    m_position = qRound64(newPos);
    emit positionChanged();
}

void TimelineEngine::clearWindowId() {
    if (m_windowId == 0) return;
    qDebug() << "clearWindowId: native video window was destroyed, dropping stale handle" << m_windowId.load();
    m_windowId = 0;
}

void TimelineEngine::wakeUpForVideoOutput() {
    if (!m_pipeline || m_layers.isEmpty()) return;

    GstState currentState, pendingState;
    GstStateChangeReturn stateRet = gst_element_get_state(
        GST_ELEMENT(m_pipeline), &currentState, &pendingState, 0);

    if (currentState >= GST_STATE_PAUSED ||
        pendingState >= GST_STATE_PAUSED ||
        stateRet == GST_STATE_CHANGE_ASYNC) {
        refreshVideo();
        return;
    }

    // Klipek számolása az összes layer-ből
    guint numClips = 0;
    for (GESLayer *layer : m_layers.values()) {
        GList *clips = ges_layer_get_clips(layer);
        numClips += g_list_length(clips);
        g_list_free_full(clips, gst_object_unref);
    }

    if (numClips > 0 && currentState <= GST_STATE_READY) {
        refreshVideo();
        if (gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE) {
            // Pitivi pattern: mentjük az aktuális pozíciót seek-hez
            m_nextSeek = m_position;
            m_nextSeekFast = false;
            m_nextSeekScrub = false;
            addAsyncTimeout("wakeUpForVideoOutput: waking up", 5);
        }
    }
}

void TimelineEngine::setWindowId(qulonglong windowId) {
    if (isGLVideoSink()) return; // native-window path only
    if (m_windowId != windowId && windowId != 0) {
        m_windowId = windowId;

        if (m_commitPending) {
            qDebug() << "setWindowId: commit pending, skipping state change";
            return;
        }

        wakeUpForVideoOutput();
    }
}

bool TimelineEngine::installGLSink() {
    if (!m_pipeline || !m_glVideoItem || m_glSinkInstalled) return false;

    GstState current;
    gst_element_get_state(GST_ELEMENT(m_pipeline), &current, NULL, 0);
    if (current != GST_STATE_NULL) {
        // Not the normal path (videoOutputReady() keeps the pipeline
        // parked at NULL until a sink exists) - only reachable via a
        // scene-graph invalidation re-initializing the GL item while the
        // pipeline was already running. ges_pipeline_preview_set_video_
        // sink() requires GST_STATE_NULL, so force it there first.
        qWarning() << "installGLSink: pipeline not in NULL state (" << current << "), forcing it there";
        resetPlaybackStateForForcedStop();
        gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_NULL);
    }

    GstElement *sinkElement = nullptr;
    GstElement *grade = ClipEffects::makeTimelineGrade(m_timelineGrade, m_projectDir, m_glMode);
    GstElement *sinkBin = Qml6GLSink::makeSinkBin(m_glVideoItem, &sinkElement, m_glMode ? Qml6GLSink::Upstream::GLMemory : Qml6GLSink::Upstream::SystemMemory,
                                                  false, grade);
    if (!sinkBin) {
        qWarning() << "installGLSink: Qml6GLSink::makeSinkBin() failed";
        return false;
    }
    // gst_bin_new() returns a floating ref; ges_pipeline_preview_set_video_
    // sink() is (transfer none) and only gst_object_ref()s it - it does NOT
    // sink the floating ref, same reason GES's own autovideosink fallback
    // (ges-pipeline.c) does gst_object_ref_sink() before handing a sink
    // over. Keep our own sunk ref in m_glSinkBin for teardown.
    gst_object_ref_sink(sinkBin);
    ges_pipeline_preview_set_video_sink(m_pipeline, sinkBin);

    // Verify GES really adopted our sink by reading the property back,
    // rather than by sampling the bin's state. An earlier version checked
    // for GST_STATE_READY here and so failed 100% of the time: GES's
    // ges_pipeline_preview_set_video_sink() only forwards the element to
    // playsink's "video-sink" property, and playsink merely stores it - it
    // does NOT pre-roll or even READY the sink. The sink's state follows
    // the pipeline's, so while we're parked at NULL (the normal path -
    // videoOutputReady() holds us here until a sink exists) the bin is
    // legitimately at NULL and there is nothing to wait for. Verified
    // against GES 1.24.2 with a standalone GESPipeline: the bin reads back
    // GST_STATE_NULL / GST_STATE_CHANGE_SUCCESS right after installation
    // and only reaches PAUSED once the pipeline itself does.
    GstElement *installed = nullptr;
    g_object_get(m_pipeline, "video-sink", &installed, NULL);
    const bool adopted = (installed == sinkBin);
    if (installed) gst_object_unref(installed);
    if (!adopted) {
        qWarning() << "installGLSink: GES did not adopt our sink bin - falling back to its own autovideosink";
        gst_object_unref(sinkBin);
        return false;
    }

    m_glSinkBin = sinkBin;
    m_glSinkElement = sinkElement;
    m_timelineGradeEl = grade && GST_OBJECT_PARENT(grade) == GST_OBJECT(sinkBin) ? grade : nullptr;
    m_glSinkInstalled = true;
    if (GstPad *pad = gst_element_get_static_pad(sinkElement, "sink")) {
        using Until = std::shared_ptr<std::atomic<gint64>>;
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM,
            [](GstPad *, GstPadProbeInfo *info, gpointer data) -> GstPadProbeReturn {
                return GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info)) == GST_EVENT_QOS
                        && g_get_monotonic_time() < static_cast<Until *>(data)->get()->load()
                    ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;
            }, new Until(m_lateWordsFrom), [](gpointer p) { delete static_cast<Until *>(p); });
        gst_object_unref(pad);
    }
    return true;
}

void TimelineEngine::setGLVideoItem(QQuickItem *item) {
    if (!isGLVideoSink()) return;
    if (m_glVideoItem == item && m_glSinkInstalled) return;

    m_glVideoItem = item;
    if (!item) return;

    if (!installGLSink()) {
        qWarning() << "setGLVideoItem: installGLSink() failed - video output unavailable this session";
        return;
    }

    if (m_commitPending) {
        qDebug() << "setGLVideoItem: commit pending, skipping wake-up";
        return;
    }
    wakeUpForVideoOutput();

    // Mirrors onCommitCompleted()'s m_playRequestedAfterCommit handling -
    // a play() that arrived while the GL item didn't exist yet is honoured
    // now that video output is finally ready.
    if (m_playRequestedAfterCommit) {
        m_playRequestedAfterCommit = false;
        qDebug() << "setGLVideoItem: starting playback requested while video output was unavailable";
        play();
    }
}

void TimelineEngine::clearGLVideoItem() {
    if (!isGLVideoSink()) return;
    m_glVideoItem = nullptr;
    if (!m_glSinkInstalled) return;

    qDebug() << "clearGLVideoItem: GL video item destroyed, tearing down the pipeline's video output";
    releaseHeldFrame("video item destroyed");
    if (m_frameWatchProbe) setFrameWatch(false);   // the probe sits on this sink's pad
    m_glSinkInstalled = false;
    m_glSinkElement = nullptr;
    m_timelineGradeEl = nullptr;
    // The pipeline is forced to NULL below behind play()/pause()'s back:
    // keep the UI state (playing flag, position timer, watchdog) in step,
    // or the playhead keeps dead-reckoning on a stopped pipeline and an
    // armed watchdog later re-PAUSEs it without any video sink.
    resetPlaybackStateForForcedStop();
    if (m_pipeline) {
        gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_NULL);
        ges_pipeline_preview_set_video_sink(m_pipeline, nullptr);
    }
    if (m_glSinkBin) {
        gst_object_unref(m_glSinkBin);
        m_glSinkBin = nullptr;
    }
}

void TimelineEngine::refreshVideo() {
    if (!m_pipeline) return;
    if (isGLVideoSink()) return; // qml6glsink repaints via QQuickItem::update() - no expose() needed

    GstElement *video_sink = NULL;
    g_object_get(m_pipeline, "video-sink", &video_sink, NULL);

    if (video_sink) {
        if (GST_IS_VIDEO_OVERLAY(video_sink)) {
            if (m_windowId != 0) {
                gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(video_sink), m_windowId.load());
            }
            gst_video_overlay_expose(GST_VIDEO_OVERLAY(video_sink));
        }
        gst_object_unref(video_sink);
    }
}

QString TimelineEngine::captureCurrentFrame(const QString &outputPath) {
    if (!m_pipeline) return QString();

    int width = ProjectSettings::value("project/width", 1920).toInt();
    int height = ProjectSettings::value("project/height", 1080).toInt();
    if (width <= 0) width = 1920;
    if (height <= 0) height = 1080;

    // KNOWN NOT WORKING YET: ges_pipeline_save_thumbnail()/
    // ges_pipeline_get_thumbnail_rgb24() reliably fail here. Diagnosed so
    // far (not yet root-caused): gst_element_get_state() on m_pipeline
    // reports state=READY, pending=PAUSED, return=ASYNC and never
    // resolves - even blocking for 2 real seconds - DESPITE the native
    // video overlay visibly rendering correct frames at the same moment
    // (confirmed by screenshotting the actual X11 overlay window). So
    // the top-level GESPipeline's own async state-change handshake is
    // stuck even though playback genuinely works - GES's thumbnail API
    // apparently requires that top-level handshake to have completed and
    // bails out otherwise. Root cause not yet found; see TODO.txt.
    GError *err = nullptr;
    gboolean ok = ges_pipeline_save_thumbnail(m_pipeline, width, height, "jpeg",
                                               outputPath.toUtf8().constData(), &err);
    if (!ok) {
        qWarning() << "captureCurrentFrame: ges_pipeline_save_thumbnail failed:"
                   << (err ? err->message : "unknown error");
        if (err) g_error_free(err);
        return QString();
    }
    return outputPath;
}

bool TimelineEngine::copyLastCanvasFrame(QImage *rgba, qint64 *ptsNs, QString *err, QString *capsOut,
                                         qint64 *mapUs) const
{
    auto fail = [err](const char *why) {
        if (err) *err = QString::fromLatin1(why);
        return false;
    };
    if (!isGLVideoSink()) return fail("native_sink");
    if (!m_glSinkElement || !m_glSinkInstalled) return fail("no_preview_sink");
    GstSample *sample = nullptr;
    g_object_get(m_glSinkElement, "last-sample", &sample, nullptr);
    if (!sample) return fail("not_prerolled");
    bool ok = false;
    const char *why = "bad_format";
    GstCaps *caps = gst_sample_get_caps(sample);   // transfer none
    GstBuffer *buf = gst_sample_get_buffer(sample); // transfer none
    GstVideoInfo info;
    GstVideoFrame frame;
    if (caps && buf && gst_video_info_from_caps(&info, caps)
            && GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_RGBA) {
        QElapsedTimer t;
        t.start();
        if (gst_video_frame_map(&frame, &info, buf, GST_MAP_READ)) {
            const int w = GST_VIDEO_FRAME_WIDTH(&frame), h = GST_VIDEO_FRAME_HEIGHT(&frame);
            const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
            const auto *px = static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
            if (rgba) {
                QImage img(w, h, QImage::Format_RGBA8888);
                if (!img.isNull()) {
                    for (int y = 0; y < h; ++y) memcpy(img.scanLine(y), px + qint64(y) * stride, size_t(w) * 4);
                    *rgba = img;
                    ok = true;
                }
            } else {
                ok = true;
            }
            if (ptsNs) *ptsNs = qint64(GST_BUFFER_PTS(buf));
            if (capsOut) {
                gchar *cs = gst_caps_to_string(caps);
                *capsOut = QString::fromUtf8(cs);
                g_free(cs);
            }
            gst_video_frame_unmap(&frame);
            if (mapUs) *mapUs = t.nsecsElapsed() / 1000;
            if (!ok) why = "map_failed";
        } else {
            why = "map_failed";
        }
    }
    gst_sample_unref(sample);
    return ok ? true : fail(why);
}

QString TimelineEngine::previewSinkProblem() const
{
    if (!isGLVideoSink()) return QStringLiteral("native_sink");
    if (!m_glSinkElement || !m_glSinkInstalled) return QStringLiteral("no_preview_sink");
    return QString();
}

qint64 TimelineEngine::lastCanvasPtsNs() const
{
    if (!isGLVideoSink() || !m_glSinkElement || !m_glSinkInstalled) return -1;
    GstSample *sample = nullptr;
    g_object_get(m_glSinkElement, "last-sample", &sample, nullptr);
    if (!sample) return -1;
    GstBuffer *buf = gst_sample_get_buffer(sample);   // transfer none
    const qint64 pts = (buf && GST_BUFFER_PTS_IS_VALID(buf)) ? qint64(GST_BUFFER_PTS(buf)) : -1;
    gst_sample_unref(sample);
    return pts;
}

bool TimelineEngine::previewSettled() const
{
    return !m_commitPending && !m_commitInFlight && !m_hasPendingClips && !isBusyAsync() && !m_isSeeking
           && !m_reloadingAssets && !m_hasAssetWaitClips;
}

void TimelineEngine::setTransientSeek(bool on)
{
    if (m_transientSeek == on) return;
    m_transientSeek = on;
    emit transientSeekChanged();
}

QString TimelineEngine::grabCanvasFrame(const QString &outputPath)
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API") || !m_glSinkElement) return QString();
    QImage img;
    qint64 pts = 0;
    QString caps;
    if (!copyLastCanvasFrame(&img, &pts, nullptr, &caps)) return QString();
    QString json;
    const int w = img.width(), h = img.height();
    QFile f(outputPath);
    if (f.open(QIODevice::WriteOnly)) {
        for (int y = 0; y < h; ++y) f.write(reinterpret_cast<const char *>(img.constScanLine(y)), qint64(w) * 4);
        f.close();
        json = QStringLiteral("{\"width\": %1, \"height\": %2, \"stride\": %3, \"pts\": %4, \"caps\": \"%5\"}")
                   .arg(w).arg(h).arg(w * 4).arg(pts)
                   .arg(caps.replace('"', '\''));
        QFile j(outputPath + QStringLiteral(".json"));
        if (j.open(QIODevice::WriteOnly)) j.write(json.toUtf8());
    }
    return json;
}

namespace {
// image://heldframe/<engine key>/<serial>: one held picture per engine.
QMutex g_heldMutex;
QHash<QString, QImage> g_heldFrames;

class HeldFrameProvider : public QQuickImageProvider
{
public:
    HeldFrameProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        QImage img;
        {
            QMutexLocker lock(&g_heldMutex);
            img = g_heldFrames.value(id.section(QLatin1Char('/'), 0, 0));
        }
        if (size) *size = img.size();
        return img;
    }
};

// Largest RGB value on an 8 px grid (frame watch / hold logging).
int sampledMax(const QImage &img)
{
    int mx = 0;
    for (int y = 4; y < img.height(); y += 8) {
        const uchar *row = img.constScanLine(y);
        for (int x = 4; x < img.width(); x += 8)
            mx = std::max({mx, int(row[x * 4]), int(row[x * 4 + 1]), int(row[x * 4 + 2])});
    }
    return mx;
}
} // namespace

QQuickImageProvider *TimelineEngine::createHeldFrameProvider()
{
    return new HeldFrameProvider();
}

QString TimelineEngine::heldFrameKey() const
{
    return QString::number(quintptr(this), 16) + QLatin1Char('/') + QString::number(m_heldFrameSerial);
}

void TimelineEngine::frameWatchNote(const QVariantMap &entry)
{
    if (!m_frameWatchProbe) return;
    QVariantMap m = entry;
    QMutexLocker lock(&m_frameWatchMutex);
    m["ms"] = m_frameWatchClock.elapsed();
    m_frameWatchLog.append(m);
}

void TimelineEngine::holdFrame()
{
    if (m_frameHeld) {
        // Still holding the picture from before an earlier rebuild that has
        // not settled yet: keep it (the sink may show a cleared / re-preroll
        // frame by now), only extend the safety timeout.
        m_holdTimeout->start();
        return;
    }
    if (!isGLVideoSink() || !m_glSinkInstalled || m_playing) return;
    QImage img;
    QString err;
    qint64 mapUs = 0;
    if (!copyLastCanvasFrame(&img, nullptr, &err, nullptr, &mapUs) || img.isNull()) {
        qDebug() << "holdFrame: no picture to hold (" << err << ")";
        return;
    }
    {
        QMutexLocker lock(&g_heldMutex);
        g_heldFrames.insert(QString::number(quintptr(this), 16), img);
    }
    ++m_heldFrameSerial;
    m_frameHeld = true;
    m_holdRelease->stop();
    m_holdTimeout->start();
    qDebug() << "holdFrame: holding the monitor picture over the rebuild (" << img.width() << "x"
             << img.height() << ", copy" << mapUs << "us)";
    frameWatchNote({{"hold", true}, {"max", sampledMax(img)}, {"copyUs", mapUs}});
    emit frameHeldChanged();
}

void TimelineEngine::maybeReleaseHeldFrame()
{
    if (m_frameHeld && previewSettled() && m_nextSeek < 0 && !m_commitWanted) m_holdRelease->start();
}

void TimelineEngine::releaseHeldFrame(const char *why)
{
    if (!m_frameHeld) return;
    m_frameHeld = false;
    m_holdRelease->stop();
    m_holdTimeout->stop();
    {
        QMutexLocker lock(&g_heldMutex);
        g_heldFrames.remove(QString::number(quintptr(this), 16));
    }
    qDebug() << "holdFrame: released (" << why << ")";
    frameWatchNote({{"hold", false}, {"why", QString::fromLatin1(why)}});
    emit frameHeldChanged();
}

GstPadProbeReturn TimelineEngine::frameWatchProbe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    auto *self = static_cast<TimelineEngine *>(data);
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);   // transfer none
    GstCaps *caps = gst_pad_get_current_caps(pad);       // transfer full
    QVariantMap m;
    GstVideoInfo vi;
    GstVideoFrame frame;
    if (buf && caps && gst_video_info_from_caps(&vi, caps) && GST_VIDEO_INFO_FORMAT(&vi) == GST_VIDEO_FORMAT_RGBA
            && gst_video_frame_map(&frame, &vi, buf, GST_MAP_READ)) {
        const int w = GST_VIDEO_FRAME_WIDTH(&frame), h = GST_VIDEO_FRAME_HEIGHT(&frame);
        const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        const auto *px = static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
        int mx = 0, lit = 0, n = 0, x0 = w, y0 = h, x1 = -1, y1 = -1;
        for (int y = 4; y < h; y += 8) {
            const uchar *row = px + qint64(y) * stride;
            for (int x = 4; x < w; x += 8) {
                const uchar *p = row + x * 4;
                const int v = std::max({int(p[0]), int(p[1]), int(p[2])});
                mx = std::max(mx, v);
                ++n;
                if (v > 24) {
                    ++lit;
                    x0 = std::min(x0, x); y0 = std::min(y0, y);
                    x1 = std::max(x1, x); y1 = std::max(y1, y);
                }
            }
        }
        gst_video_frame_unmap(&frame);
        m["max"] = mx;
        m["lit"] = n ? double(lit) / n : 0.0;
        m["bbox"] = x1 >= 0 ? QVariant(QVariantList{x0, y0, x1, y1}) : QVariant();
    } else {
        m["max"] = -1;
    }
    if (caps) gst_caps_unref(caps);
    m["pts"] = (buf && GST_BUFFER_PTS_IS_VALID(buf)) ? qint64(GST_BUFFER_PTS(buf)) : qint64(-1);
    QMutexLocker lock(&self->m_frameWatchMutex);
    m["ms"] = self->m_frameWatchClock.elapsed();
    self->m_frameWatchLog.append(m);
    return GST_PAD_PROBE_OK;
}

bool TimelineEngine::setFrameWatch(bool on)
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API") || !m_glSinkElement) return false;
    GstPad *pad = gst_element_get_static_pad(m_glSinkElement, "sink");   // transfer full
    if (!pad) return false;
    if (m_frameWatchProbe) {
        gst_pad_remove_probe(pad, m_frameWatchProbe);
        m_frameWatchProbe = 0;
    }
    if (on) {
        {
            QMutexLocker lock(&m_frameWatchMutex);
            m_frameWatchLog.clear();
            m_frameWatchClock.start();
        }
        m_frameWatchProbe = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, frameWatchProbe, this, nullptr);
    }
    gst_object_unref(pad);
    return !on || m_frameWatchProbe != 0;
}

QVariantList TimelineEngine::frameWatchLog()
{
    QMutexLocker lock(&m_frameWatchMutex);
    return m_frameWatchLog;
}

void TimelineEngine::applyDecoderRanks(const QString &preferred) {
    const QString decoder = GlTimeline::effectiveDecoder(preferred);
    // Same technique VideoEngine uses for the Source Monitor: GStreamer
    // registry ranks are process-global, so boosting the preferred
    // decoder's rank here also governs which element decodebin picks the
    // NEXT time it autoplugs a video stream - including inside this
    // engine's GESPipeline.
    // Decoder factory names are looked up dynamically (see
    // GstElementDiscovery.h) instead of matched against a hand-maintained
    // list, so a GStreamer release renaming a decoder element can't silently
    // stop this rank-boosting from working.
    GstRegistry *registry = gst_registry_get();

    const QStringList nvDecoders = GstElementDiscovery::allDecoderFactories("nvidia");
    const QStringList vaDecoders = GstElementDiscovery::allDecoderFactories("vaapi");

    for (const QString &name : nvDecoders + vaDecoders) {
        GstPluginFeature *feature = gst_registry_lookup_feature(registry, name.toUtf8().constData());
        if (feature) {
            gst_plugin_feature_set_rank(feature, GST_RANK_MARGINAL);
            gst_object_unref(feature);
        }
    }

    const QStringList boost = (decoder == "nvidia") ? nvDecoders
                             : (decoder == "vaapi") ? vaDecoders
                             : QStringList();
    for (const QString &name : boost) {
        GstPluginFeature *feature = gst_registry_lookup_feature(registry, name.toUtf8().constData());
        if (feature) {
            gst_plugin_feature_set_rank(feature, GST_RANK_PRIMARY + 1);
            gst_object_unref(feature);
        }
    }
    // For "cpu", every hardware decoder stays at MARGINAL, so software
    // decoders win the autoplug.
}

void TimelineEngine::setDecoderPreference(const QString &decoder) {
    bool changed = (m_decoderPreference != decoder);
    m_decoderPreference = decoder;

    // Re-applying the ranks even when unchanged is cheap and harmless -
    // it's what actually makes the preference take effect for whichever
    // clip decodebin autoplugs next.
    applyDecoderRanks(decoder);

    if (!changed || !m_pipeline) return;

    // The ranks above only affect NEW decoder elements - a decodebin that
    // already autoplugged a clip with the old decoder won't swap it live.
    // The only reliable way to actually switch the live preview's decoder
    // is to tear down and rebuild the whole GESPipeline/GESTimeline, the
    // same way VideoEngine rebuilds playbin for the Source Monitor.
    qDebug() << "setDecoderPreference: rebuilding pipeline for decoder" << decoder;

    bool wasPlaying = m_playing;
    qint64 resumePos = m_position;

    m_positionTimer->stop();
    m_playing = false;
    emit playingChanged();

    destroyPipeline();
    createPipeline();

    // destroyPipeline() wiped the GES layers/clips - m_windowId is untouched
    // (the QML VideoOutput widget itself was never destroyed), so the new
    // pipeline's bus_sync_handler can embed into it immediately once a clip
    // is loaded again.
    m_nextSeek = resumePos;
    m_nextSeekFast = false;
    m_nextSeekScrub = false;
    m_resumePlayAfterDecoderChange = wasPlaying;

    // QML owns the actual clip list (TimelineEngine doesn't retain it after
    // setClips() converts it into GES objects), so ask it to repopulate the
    // freshly-created, empty timeline.
    emit decoderPreferenceApplied();
}

// Elements with sizes in project pixels have to know that the preview
// composites smaller frames. GES builds (and re-adds) them on its own
// threads, so they are caught here rather than where the effect is created.
void TimelineEngine::onDeepElementAdded(GstBin *, GstBin *, GstElement *element, gpointer self) {
    GstElementFactory *f = gst_element_get_factory(element);
    if (f && g_strcmp0(GST_OBJECT_NAME(f), "gccoverlay") == 0)
        g_object_set(element, "preview-divisor", static_cast<TimelineEngine *>(self)->m_previewScale.load(), nullptr);
}

// GL mode: the video track composites at 1/N, each source being scaled in the
// first render pass after its decoder ("preview-divisor",
// patches/ges-gl-mode.patch). Clip transforms stay in project pixels.
// false: not GL mode, or a GES without the patch.
bool TimelineEngine::hasEarlyPreviewScale() const {
    if (!m_glMode || !m_timeline || !m_pipeline) return false;
    return g_object_class_find_property(G_OBJECT_CLASS(g_type_class_peek(GES_TYPE_TRACK)), "preview-divisor") != nullptr;
}

bool TimelineEngine::applyEarlyPreviewScale() {
    if (!hasEarlyPreviewScale()) return false;
    const int divisor = m_previewScale;
    NestedSource::setDivisor(m_nestedPreview, divisor);
    bool applied = false;
    GList *tracks = ges_timeline_get_tracks(m_timeline);
    for (GList *t = tracks; t; t = t->next) {
        if (GES_TRACK(t->data)->type != GES_TRACK_TYPE_VIDEO) continue;
        g_object_set(t->data, "preview-divisor", divisor, nullptr);
        applied = true;
    }
    g_list_free_full(tracks, gst_object_unref);
    if (!applied) return false;

    GstIterator *it = gst_bin_iterate_all_by_element_factory_name(GST_BIN(m_pipeline), "gccoverlay");
    gst_iterator_foreach(it, [](const GValue *v, gpointer n) {
        g_object_set(g_value_get_object(v), "preview-divisor", GPOINTER_TO_INT(n), nullptr);
    }, GINT_TO_POINTER(divisor));
    gst_iterator_free(it);
    return true;
}

void TimelineEngine::setPreviewScale(int denominator) {
    if (!m_pipeline) return;
    if (denominator < 1) denominator = 1;

    if (hasEarlyPreviewScale()) {
        if (m_previewScale == denominator) return;
        // Nothing may be streaming while the sizes change: the elements would
        // negotiate against a mix of old and new ones and stop with
        // not-negotiated (seen when switching during playback).
        const bool resume = m_playing || m_resumePlayAfterRescale;
        const qint64 position = m_position;
        const bool restart = quiesceToReady("preview scale change");
        m_previewScale = denominator;
        applyEarlyPreviewScale();
        qDebug() << "setPreviewScale: compositing at 1/" << denominator;
        if (!restart) return;
        if (m_playing) {
            m_playing = false;
            m_positionTimer->stop();
            emit playingChanged();
        }
        seekImpl(position, false, false);   // wakes the pipeline up, then seeks
        m_resumePlayAfterRescale = resume;
        return;
    }

    // playbin (which GESPipeline wraps) supports changing "video-filter"
    // at runtime and relinks its internal video path itself - no need to
    // force the pipeline through READY first (an earlier attempt at that
    // "to be safe" bypassed play()/pause()/seek()'s ASYNC_DONE and
    // dead-reckoning bookkeeping and caused its own glitches).

    if (denominator == 1) {
        g_object_set(m_pipeline, "video-filter", nullptr, nullptr);
        qDebug() << "setPreviewScale: full resolution (filter cleared)";
        return;
    }

    int baseWidth = m_ownCanvas.width > 0 ? m_ownCanvas.width : ProjectSettings::value("project/width", 1920).toInt();
    int baseHeight = m_ownCanvas.width > 0 ? m_ownCanvas.height : ProjectSettings::value("project/height", 1080).toInt();
    // "Automatic" profile projects store width/height as "auto" -
    // QVariant::toInt() on that is 0, so fall back to a sane default
    // rather than asking videoscale to target a 0x0 frame.
    if (baseWidth <= 0) baseWidth = 1920;
    if (baseHeight <= 0) baseHeight = 1080;
    // Even dimensions (4:2:0): round the divided size down to even.
    int width = qMax(16, (baseWidth / denominator) & ~1);
    int height = qMax(16, (baseHeight / denominator) & ~1);

    GstElement *filterBin = gst_bin_new("preview-scale-bin");
    GstElement *scale = gst_element_factory_make(m_glMode ? "glcolorscale" : "videoscale", nullptr);
    GstElement *capsfilter = gst_element_factory_make("capsfilter", nullptr);
    if (!filterBin || !scale || !capsfilter) {
        qWarning() << "setPreviewScale: failed to create videoscale/capsfilter elements";
        // Nothing has been added to the bin yet at this point, so each
        // successfully-created element/bin still owns its own standalone
        // ref and must be unreffed individually - previously these were
        // just leaked on this path.
        if (filterBin) gst_object_unref(filterBin);
        if (scale) gst_object_unref(scale);
        if (capsfilter) gst_object_unref(capsfilter);
        return;
    }

    GstCaps *caps = gst_caps_new_simple(
        "video/x-raw",
        "width", G_TYPE_INT, width,
        "height", G_TYPE_INT, height,
        nullptr
    );
    if (m_glMode)
        gst_caps_set_features_simple(caps, gst_caps_features_new("memory:GLMemory", NULL));
    g_object_set(capsfilter, "caps", caps, nullptr);
    gst_caps_unref(caps);

    gst_bin_add_many(GST_BIN(filterBin), scale, capsfilter, nullptr);
    // gst_bin_add_many() above already took ownership of scale/capsfilter -
    // from here on, cleanup on failure only needs to unref filterBin
    // itself (which releases its children too), never scale/capsfilter
    // directly.
    if (!gst_element_link(scale, capsfilter)) {
        qWarning() << "setPreviewScale: failed to link videoscale to capsfilter";
        gst_object_unref(filterBin);
        return;
    }

    GstPad *sinkPad = gst_element_get_static_pad(scale, "sink");
    GstPad *srcPad = gst_element_get_static_pad(capsfilter, "src");
    GstPad *sinkGhost = sinkPad ? gst_ghost_pad_new("sink", sinkPad) : nullptr;
    GstPad *srcGhost = srcPad ? gst_ghost_pad_new("src", srcPad) : nullptr;
    if (sinkPad) gst_object_unref(sinkPad);
    if (srcPad) gst_object_unref(srcPad);

    if (!sinkGhost || !srcGhost || !gst_element_add_pad(filterBin, sinkGhost)
        || !gst_element_add_pad(filterBin, srcGhost)) {
        qWarning() << "setPreviewScale: failed to create/add ghost pads - installing a bin "
                      "without working pads would just produce a GStreamer bus error, not scale anything";
        // gst_element_add_pad() takes ownership of the pad only on
        // success - a ghost pad that failed to be added (or was never
        // created) must be unreffed ourselves to avoid leaking it.
        if (sinkGhost && GST_OBJECT_PARENT(sinkGhost) != GST_OBJECT(filterBin)) gst_object_unref(sinkGhost);
        if (srcGhost && GST_OBJECT_PARENT(srcGhost) != GST_OBJECT(filterBin)) gst_object_unref(srcGhost);
        gst_object_unref(filterBin);
        return;
    }

    // Do NOT unref filterBin after this. An earlier attempt to "fix" an
    // assumed leak here (assuming playbin's video-filter setter dups its
    // own reference the way g_value_dup_object would) added an
    // unref right after this call - that was wrong and caused a
    // use-after-free: the SECOND time the preview scale was changed,
    // playbin's internal replacement of the OLD filter bin crashed deep
    // inside a nested g_object_set()/g_object_unref() call, because our
    // extra unref had already dropped the bin to refcount 0 and freed it
    // while playbin was still the only thing meant to hold it. Confirmed
    // by a live crash with this exact backtrace after switching Full ->
    // Quarter -> another scale. This one-bin-per-change reference is a
    // bounded, minor leak (at most one bin per manual scale change by the
    // user) and is far safer than risking a use-after-free in a hot
    // GStreamer property path - do not "fix" it again without first
    // confirming (not assuming) playbin's actual ownership semantics for
    // this property in this exact GStreamer version.
    g_object_set(m_pipeline, "video-filter", filterBin, nullptr);
    qDebug() << "setPreviewScale: 1/" << denominator << "->" << width << "x" << height;
}

bool TimelineEngine::setClipEffectParam(const QString &clipId, const QString &effectId,
                                         const QString &param, const QVariant &value) {
    GESClip *clip = m_clipObjects.value(clipId, nullptr);
    if (!clip) {
        qWarning() << "setClipEffectParam: no live clip for" << clipId;
        return false;
    }
    const bool ok = ClipEffects::setParam(clip, effectId, param, value, m_projectDir);
    if (ok) emit clipEffectParamSet();
    return ok;
}

// True when the element got a new graph.
static bool applyTimelineGraph(GstElement *el, const QString &gradeJson, const QString &projectDir) {
    if (!el) return false;
    const QByteArray graph = ClipEffects::timelineGraph(gradeJson, projectDir).toUtf8();
    gchar *now = nullptr;
    g_object_get(el, "graph", &now, nullptr);
    const bool same = graph == QByteArray(now ? now : "");
    g_free(now);
    if (!same) g_object_set(el, "graph", graph.isEmpty() ? nullptr : graph.constData(), nullptr);
    return !same;
}

void TimelineEngine::setTimelineGrade(const QString &gradeJson) {
    if (gradeJson == m_timelineGrade) return;
    m_timelineGrade = gradeJson;
    if (applyTimelineGraph(m_timelineGradeEl, gradeJson, m_projectDir) && !m_playing && m_totalDuration > 0)
        seekImpl(m_position, false, false);     // a paused pipeline renders nothing until asked
}

void TimelineEngine::refreshTimelineGradePaths() {      // the project's folder is another one
    applyTimelineGraph(m_timelineGradeEl, m_timelineGrade, m_projectDir);
}

GstElement *TimelineEngine::gradeElement(const QString &clipId) const {
    if (clipId == QLatin1String(ClipEffects::kTimelineGradeId)) return m_timelineGradeEl;
    GESClip *clip = clipId.isEmpty() ? nullptr : m_clipObjects.value(clipId, nullptr);
    return clip ? ClipEffects::gradeGraphElement(clip) : nullptr;
}

bool TimelineEngine::gradeProbe(const QString &clipId, const QString &node, int width) {
    if (clipId != QLatin1String(ClipEffects::kTimelineGradeId))
        return ClipEffects::setGradeProbe(m_clipObjects.value(clipId, nullptr), node, width);
    if (!m_timelineGradeEl) return false;
    g_object_set(m_timelineGradeEl, "probe-width", width, "probe-node", node.toUtf8().constData(), nullptr);
    return true;
}

bool TimelineEngine::gradeThumbs(const QString &clipId, bool on, int width) {
    if (clipId != QLatin1String(ClipEffects::kTimelineGradeId))
        return ClipEffects::setGradeNodeThumbs(m_clipObjects.value(clipId, nullptr), on, width);
    if (!m_timelineGradeEl) return false;
    g_object_set(m_timelineGradeEl, "node-thumb-width", width, "node-thumbs", gboolean(on), nullptr);
    return true;
}

bool TimelineEngine::setClipGradeLive(const QString &clipId, const QString &gradeJson) {
    if (clipId == QLatin1String(ClipEffects::kTimelineGradeId)) {
        const bool changed = applyTimelineGraph(m_timelineGradeEl, gradeJson, m_projectDir);
        if (changed) m_timelineGrade = gradeJson;
        if (m_timelineGradeEl) emit clipEffectParamSet();
        return m_timelineGradeEl != nullptr;
    }
    GESClip *clip = m_clipObjects.value(clipId, nullptr);
    if (!clip) {
        qWarning() << "setClipGradeLive: no live clip for" << clipId;
        return false;
    }
    QJsonParseError err;
    const QJsonDocument d = QJsonDocument::fromJson(gradeJson.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !d.isObject()) {
        qWarning() << "setClipGradeLive: invalid grade JSON:" << err.errorString();
        return false;
    }
    const QJsonObject grade = d.object();
    const QString gradeId = grade.value(QLatin1String("id")).toString(QStringLiteral("grade"));
    const bool ok = ClipEffects::setParam(clip, gradeId, QString::fromLatin1(ClipEffects::kGradeGraphParam),
                                          ClipEffects::gradeGraphJson(ObjectLinks::resolvedGrade(grade)), m_projectDir);
    if (ok) emit clipEffectParamSet();
    return ok;
}

bool TimelineEngine::setGradeNodeThumbs(const QString &clipId, bool on, int width) {
    const QString target = on ? clipId : QString();
    if (!m_nodeThumbClip.isEmpty() && m_nodeThumbClip != target) {
        gradeThumbs(m_nodeThumbClip, false, m_nodeThumbWidth);
        NodeThumbs::clear(m_nodeThumbClip);
    }
    m_nodeThumbClip = target;
    m_nodeThumbWidth = qBound(8, width, 512);
    if (target.isEmpty()) return true;
    const bool found = gradeThumbs(target, true, m_nodeThumbWidth);
    // A paused pipeline renders nothing until asked: refresh the frame once
    // so the first atlas arrives now.
    if (found && !m_playing && m_totalDuration > 0) seekImpl(m_position, false, false);
    return found;
}

void TimelineEngine::pauseGradeNodeThumbs(bool paused) {
    if (m_nodeThumbClip.isEmpty()) return;
    const bool found = gradeThumbs(m_nodeThumbClip, !paused, m_nodeThumbWidth);
    if (found && !paused && !m_playing && m_totalDuration > 0) seekImpl(m_position, false, false);
}

QVariantMap TimelineEngine::gradeNodeThumbsInfo(const QString &clipId) const {
    return NodeThumbs::info(clipId);
}

bool TimelineEngine::setGradeProbe(const QString &clipId, const QString &nodeId, int width) {
    const QString target = nodeId.isEmpty() ? QString() : clipId;
    const QString node = target.isEmpty() ? QString() : nodeId;
    if (!m_probeClip.isEmpty() && m_probeClip != target)
        gradeProbe(m_probeClip, QString(), m_probeWidth);
    const bool same = target == m_probeClip && node == m_probeNode;
    m_probeClip = target;
    m_probeNode = node;
    m_probeWidth = qBound(8, width, 2048);
    if (target.isEmpty()) { m_probeImage = m_probeKeyImage = QImage(); m_probeImageNode.clear(); return true; }
    const bool found = gradeProbe(target, node, m_probeWidth);
    // A paused pipeline renders nothing until asked: refresh the frame once.
    if (found && !same && !m_playing && m_totalDuration > 0) seekImpl(m_position, false, false);
    return found;
}

bool TimelineEngine::copyGradeProbe(QImage *rgba, QString *nodeId, int *rev) const {
    if (m_probeClip.isEmpty() || m_probeImage.isNull() || m_probeImageNode != m_probeNode) return false;
    if (rgba) *rgba = m_probeImage;
    if (nodeId) *nodeId = m_probeImageNode;
    if (rev) *rev = m_probeRev;
    return true;
}

QVariantMap TimelineEngine::gradeProbeInfo() const {
    return {{QStringLiteral("clip"), m_probeClip}, {QStringLiteral("node"), m_probeImageNode},
            {QStringLiteral("width"), m_probeImage.width()}, {QStringLiteral("height"), m_probeImage.height()},
            {QStringLiteral("rev"), m_probeRev}};
}

bool TimelineEngine::setTitleParam(const QString &clipId, const QString &param,
                                    const QVariant &value) {
    GESClip *clip = m_clipObjects.value(clipId, nullptr);
    if (!clip) {
        qWarning() << "setTitleParam: no live clip for" << clipId;
        return false;
    }
    return TitleClips::setParam(clip, param, value);
}

gboolean TimelineEngine::busCallback(GstBus *bus, GstMessage *msg, gpointer data) {
    Q_UNUSED(bus);
    TimelineEngine *engine = static_cast<TimelineEngine*>(data);

    switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_EOS:
        engine->pause();
        break;

    case GST_MESSAGE_STATE_CHANGED:
        // setFrameWatch() test seam: qml6glsink drops its picture on PAUSED -> READY.
        if (engine->m_frameWatchProbe && GST_MESSAGE_SRC(msg) == GST_OBJECT(engine->m_glSinkElement)) {
            GstState oldS, newS;
            gst_message_parse_state_changed(msg, &oldS, &newS, nullptr);
            if (oldS == GST_STATE_PAUSED && newS == GST_STATE_READY) {
                QMutexLocker lock(&engine->m_frameWatchMutex);
                engine->m_frameWatchLog.append(QVariantMap{{"ms", engine->m_frameWatchClock.elapsed()},
                                                           {"cleared", true}});
            }
        }
        break;
    
    case GST_MESSAGE_ASYNC_DONE:
        qDebug() << "ASYNC_DONE received, m_nextSeek:" << engine->m_nextSeek
                 << "m_isSeeking:" << engine->m_isSeeking;

        // The end of something earlier (a commit's own preroll) while our seek
        // is still on its way: a seek sent on top of that one can be refused
        // by GES or never end. The watchdog stays armed for the real end.
        if (engine->m_isSeeking && engine->m_sentSeek != GST_SEQNUM_INVALID
            && gst_message_get_seqnum(msg) != engine->m_sentSeek) {
            qDebug() << "ASYNC_DONE: not of the running seek - waiting on" << engine->m_sentSeek
                     << "got" << gst_message_get_seqnum(msg) << sinkSeeks(GST_ELEMENT(engine->m_pipeline));
            engine->awaitSeekOnSinks(engine->m_sentSeek);
            break;
        }
        engine->m_sentSeek = GST_SEQNUM_INVALID;

        // Pitivi pattern: töröljük a timeout-ot
        engine->removeAsyncTimeout();

        // First preroll after a full rebuild: it works, disarm the watchdog.
        if (engine->m_awaitingPreroll) {
            engine->m_awaitingPreroll = false;
            engine->m_watchdogStrikes = 0;
            engine->stopPrerollWatchdog();
            emit engine->previewReady();
        }

        {
            bool wasSeeking = engine->m_isSeeking;
            // A seek queued behind an in-flight commit has not run yet: this
            // ASYNC_DONE (from the commit's own re-preroll, or an earlier
            // operation) does not confirm it. Keep m_isSeeking so the
            // playhead stays at the queued target until the seek lands.
            const bool pausing = engine->m_pausedAt >= 0;
            engine->settlePausedPosition();
            const bool seekHeldForCommit = engine->m_commitInFlight && engine->m_nextSeek >= 0;
            if (!seekHeldForCommit) engine->m_isSeeking = false;

            if (seekHeldForCommit) {
                if (!wasSeeking) {
                    // Non-seek bookkeeping only (see the else branch below).
                    if (engine->m_restoreAfterQuiesce) engine->m_restoreAfterQuiesce = false;
                    else engine->emitPosition();
                    if (engine->m_playing) {
                        engine->drResetAnchor(engine->m_position);
                        engine->m_skipSmoothingTicks = 10;
                    }
                }
            } else if (wasSeeking) {
                // Seek ASYNC_DONE: NE hívjuk emitPosition()-t.
                // A seek() már beállította a helyes m_position-t.
                // Remember this as the last position a seek actually
                // confirmed - asyncTimeoutCallback() uses it to recover
                // if a LATER seek never completes (see its comment).
                engine->m_lastGoodSeekMs = engine->m_position;
                engine->m_seekRecoveryAttempts = 0;
                if (engine->m_playing) {
                    engine->drResetAnchor(engine->m_position);
                    engine->m_drLastPipelinePos = -1;
                }
            } else {
                // Nem seek ASYNC_DONE (pause/commit/state-change)
                if (engine->m_restoreAfterQuiesce) {
                    // Re-preroll after the quiesce in setClips(): the pipeline
                    // reads ~0 here; the queued m_nextSeek below restores the
                    // real position, so keep the playhead where it is.
                    engine->m_restoreAfterQuiesce = false;
                } else if (!pausing || engine->lastCanvasPtsNs() < 0) {
                    engine->emitPosition();
                }
                if (engine->m_playing) {
                    engine->drResetAnchor(engine->m_position);
                    engine->m_skipSmoothingTicks = 10;
                }
            }
        }

        // Commit guard: a commit in flight keeps the queued seek/commit
        // waiting for its "commited". Otherwise a deferred commit goes
        // first; the queued seek then runs after that commit lands
        // (onCommitCompleted), so the seek never supersedes it.
        if (engine->m_commitInFlight) {
            qDebug() << "ASYNC_DONE: commit #" << engine->m_commitsIssued
                     << "in flight - queued seek/commit wait for commited";
        } else if (engine->m_commitWanted && engine->m_timeline) {
            qDebug() << "ASYNC_DONE: Performing deferred commit";
            const bool full = engine->m_commitPending;
            if (full) engine->addAsyncTimeout("deferred commit", 3);
            engine->issueCommit(full ? CommitKind::Full : CommitKind::Live, "deferred (ASYNC_DONE)");
        } else if (engine->m_nextSeek >= 0) {
            // Pitivi pattern: Ha van elhalasztott seek, hajtsuk végre
            qDebug() << "ASYNC_DONE: Performing queued seek to" << engine->m_nextSeek;
            qint64 seekPos = engine->m_nextSeek;
            bool seekFast = engine->m_nextSeekFast;
            bool seekScrub = engine->m_nextSeekScrub;
            engine->m_nextSeek = -1;  // Töröljük ELŐTTE, hogy ne legyen végtelen ciklus
            engine->m_nextSeekScrub = false;
            engine->seekImpl(seekPos, seekFast, seekScrub, true);
        } else if (engine->m_resumePlayAfterRescale && !engine->m_isSeeking) {
            engine->m_resumePlayAfterRescale = false;
            qDebug() << "ASYNC_DONE: resuming playback after the preview scale change";
            QMetaObject::invokeMethod(engine, [engine]() { engine->play(); }, Qt::QueuedConnection);
        }

        // A clip list that setClips() held back because an async operation
        // was in flight can now be applied - the pipeline just reported
        // ASYNC_DONE, so no decodebin is mid-preroll for the clips we are
        // about to tear down (see the deferral comment in setClips()).
        // Only if nothing NEW was started just above (queued seek /
        // deferred commit): in that case the next ASYNC_DONE retries, and
        // m_pendingClipsTimer is the final fallback either way. Queued
        // rather than called inline so the GES teardown/rebuild does not
        // run inside GStreamer's bus-message dispatch.
        if (engine->m_hasPendingClips && !engine->m_commitPending && !engine->isBusyAsync()
            && !engine->m_commitInFlight) {
            qDebug() << "ASYNC_DONE: pipeline idle again - replaying deferred clip list";
            QMetaObject::invokeMethod(engine, [engine]() {
                if (engine->m_hasPendingClips && !engine->m_commitPending && !engine->isBusyAsync()
                    && !engine->m_commitInFlight) {
                    engine->applyPendingClips();
                    engine->endRebuildIfIdle();
                }
            }, Qt::QueuedConnection);
        }
        engine->maybeReleaseHeldFrame();
        break;

    case GST_MESSAGE_ERROR: {
        GError *err;
        gchar *debug;
        gst_message_parse_error(msg, &err, &debug);
        
        if (QString(err->message) != "Internal data stream error.") {
            emit engine->error(QString::fromUtf8(err->message));
        } else {
            qWarning() << "GStreamer internal data stream error (ignoring if transient)";
            // A stream that cannot negotiate/link never recovers (unlike a
            // flush-time transient) and keeps the pipeline from prerolling
            // forever. If it is one of our preview proxies, name the file so
            // the Backend can revert just that proxy to its original.
            const QString dbg = debug ? QString::fromUtf8(debug) : QString();
            if (dbg.contains("not-negotiated") || dbg.contains("not-linked")) {
                QString failingPath;
                for (GstObject *o = GST_MESSAGE_SRC(msg); o && failingPath.isEmpty(); o = GST_OBJECT_PARENT(o)) {
                    if (!G_IS_OBJECT(o) ||
                        !g_object_class_find_property(G_OBJECT_GET_CLASS(o), "uri"))
                        continue;
                    gchar *uri = nullptr;
                    g_object_get(o, "uri", &uri, NULL);
                    if (uri) {
                        failingPath = QUrl::fromEncoded(QByteArray(uri)).toLocalFile();
                        g_free(uri);
                    }
                }
                qWarning() << "Stream negotiation failed for" << (failingPath.isEmpty() ? QString("<unknown source>") : failingPath);
                if (!failingPath.isEmpty())
                    emit engine->proxyPlaybackFailed(failingPath);
            }
        }
        
        g_error_free(err);
        g_free(debug);
        break;
    }

    case GST_MESSAGE_ELEMENT: {
        const GstStructure *s = gst_message_get_structure(msg);
        if (s && gst_structure_has_name(s, "gcs-node-probe")) {
            // Grade node input probe (gstgradegraphcommon.h): only from the
            // probed clip's current grade element.
            const QString cid = engine->m_probeClip;
            GstElement *el = engine->gradeElement(cid);
            if (!el || GST_MESSAGE_SRC(msg) != GST_OBJECT(el)) break;
            gint w = 0, h = 0;
            gboolean key = FALSE;           // the node's key follows the picture
            GstBuffer *buf = nullptr;
            gst_structure_get(s, "key", G_TYPE_BOOLEAN, &key, NULL);
            gst_structure_get(s, "width", G_TYPE_INT, &w, "height", G_TYPE_INT, &h,
                              "data", GST_TYPE_BUFFER, &buf, NULL);   // buf: transfer full
            const gchar *node = gst_structure_get_string(s, "node");
            if (buf && node && w > 0 && h > 0) {
                GstMapInfo mi;
                if (gst_buffer_map(buf, &mi, GST_MAP_READ)) {
                    const gsize cell = gsize(w) * h * 4;
                    if (mi.size >= cell * (key ? 2 : 1)) {
                        engine->m_probeImage = QImage(mi.data, w, h, w * 4, QImage::Format_RGBA8888).copy();
                        engine->m_probeKeyImage = key
                            ? QImage(mi.data + cell, w, h, w * 4, QImage::Format_RGBA8888).copy() : QImage();
                        engine->m_probeImageNode = QString::fromUtf8(node);
                        emit engine->gradeProbeChanged(++engine->m_probeRev);
                    }
                    gst_buffer_unmap(buf, &mi);
                }
            }
            if (buf) gst_buffer_unref(buf);
            break;
        }
        if (s && gst_structure_has_name(s, "gcs-node-thumbs")) {
            // Grade node thumbnails (gstgradegraphcommon.h): only the clip
            // they were switched on for; a stale element (rebuilt clip,
            // other clip) is ignored.
            const QString cid = engine->m_nodeThumbClip;
            GstElement *el = engine->gradeElement(cid);
            if (!el || GST_MESSAGE_SRC(msg) != GST_OBJECT(el)) break;
            NodeThumbs::Atlas a;
            gint count = 0, cols = 1, cw = 0, ch = 0;
            guint64 pts = 0;
            GstBuffer *buf = nullptr;
            gst_structure_get(s, "count", G_TYPE_INT, &count, "columns", G_TYPE_INT, &cols,
                              "cell-width", G_TYPE_INT, &cw, "cell-height", G_TYPE_INT, &ch,
                              "pts", G_TYPE_UINT64, &pts, "data", GST_TYPE_BUFFER, &buf, NULL);   // buf: transfer full
            const gchar *ids = gst_structure_get_string(s, "ids");
            if (buf && ids && count > 0 && cols > 0 && cw > 0 && ch > 0) {
                const int rows = (count + cols - 1) / cols;
                GstMapInfo mi;
                if (gst_buffer_map(buf, &mi, GST_MAP_READ)) {
                    if (mi.size >= gsize(cw) * cols * ch * rows * 4) {
                        a.image = QImage(mi.data, cw * cols, ch * rows, cw * cols * 4,
                                         QImage::Format_RGBA8888).copy();
                        a.ids = QString::fromUtf8(ids).split(QLatin1Char('\n'));
                        a.cellW = cw; a.cellH = ch; a.columns = cols; a.pts = pts;
                        const int rev = NodeThumbs::store(cid, std::move(a));
                        emit engine->gradeNodeThumbsChanged(cid, rev);
                    }
                    gst_buffer_unmap(buf, &mi);
                }
            }
            if (buf) gst_buffer_unref(buf);
            break;
        }
        if (s && gst_structure_has_name(s, "level")) {
            const gchar *srcRaw = GST_OBJECT_NAME(GST_MESSAGE_SRC(msg));
            const QString src = srcRaw ? QString::fromUtf8(srcRaw) : QString();
            double pl = -90, pr = -90, hl = -90, hr = -90;
            readLevelArray(s, "peak", pl, pr);
            readLevelArray(s, "decay", hl, hr);
            auto clampDb = [](double x) { return std::isfinite(x) ? qBound(-90.0, x, 6.0) : -90.0; };
            const double cpl = clampDb(pl), cpr = clampDb(pr);
            const double chl = clampDb(hl), chr = clampDb(hr);

            if (src == QLatin1String("gcsmaster")) {
                emit engine->audioLevel(QStringLiteral("master"), cpl, cpr, chl, chr);
            } else if (src.startsWith(QLatin1String("gcslvl_"))) {
                // Stage C2: per-clip meter. The element name is the
                // sanitized clip id; resolve it (directly first, then via
                // the rare sanitized-id scan) and look up the clip's
                // CURRENT track in m_appliedClips (a moved clip updates it).
                QString clipId = src.mid(7);
                if (!engine->m_appliedClips.contains(clipId)) {
                    clipId.clear();
                    for (auto it = engine->m_appliedClips.constBegin();
                         it != engine->m_appliedClips.constEnd(); ++it) {
                        if (meterElementName(it.key()) == src) { clipId = it.key(); break; }
                    }
                }
                if (!clipId.isEmpty()) {
                    const QString trackId = engine->m_appliedClips.value(clipId)
                                                .value("trackId").toString();
                    if (!trackId.isEmpty())
                        emit engine->audioLevel(trackId, cpl, cpr, chl, chr);
                }
                // Unknown clip id: ignore silently (a removed clip's last
                // messages can still be in flight).
            }
        }
        break;
    }
    default: break;
    }
    return TRUE;
}

void TimelineEngine::onTimelineCommited(GESTimeline *timeline, gpointer user_data)
{
    TimelineEngine *engine = static_cast<TimelineEngine*>(user_data);
    // Identity of the timeline GES itself just told us committed - read
    // directly from this callback's own argument, not from any separately
    // tracked counter, so there's no window where the "current" value
    // could have already moved on by the time this fires.
    qDebug() << "GES Timeline commit completed (streaming thread), timeline:" << timeline;
    QMetaObject::invokeMethod(engine, "onCommitCompleted", Qt::QueuedConnection,
                               Q_ARG(quint64, reinterpret_cast<quint64>(timeline)));
}

void TimelineEngine::onCommitCompleted(quint64 timelinePtr)
{
    if (reinterpret_cast<quint64>(m_timeline) != timelinePtr) {
        // Stale notification from a pipeline/timeline that
        // setDecoderPreference() already destroyed and replaced while
        // this was queued - acting on it would seek/play the WRONG
        // (current) pipeline using state that belonged to the old one.
        // timelinePtr is never dereferenced, only compared, so this is
        // safe even though the object it once pointed to may already be
        // freed.
        qDebug() << "onCommitCompleted: ignoring stale commit for a timeline that is no longer current";
        return;
    }

    // Commit guard: every "commited" the app sees belongs to its own commit
    // (GES issues no internal commits in normal operation), so one arriving
    // with nothing in flight is a late one for a commit the watchdog or a
    // READY quiesce already ended.
    if (!m_commitInFlight) {
        ++m_strayCommited;
        qDebug() << "onCommitCompleted: late/stray commited ignored (none in flight)";
        sweepRetainedSources("stray commited", false);
        return;
    }
    const bool wasFull = (m_inFlightKind == CommitKind::Full);
    m_commitInFlight = false;
    m_commitWatchdog->stop();
    if (!m_completingFromWatchdog) {
        ++m_commitsLanded;
        qDebug() << "COMMIT landed #" << m_commitsIssued << "after" << m_commitClock.elapsed() << "ms";
    }
    m_lastEndedCommitSerial = m_commitsIssued;
    sweepRetainedSources(m_completingFromWatchdog ? "commit watchdog" : "commit landed", false);

    qDebug() << "onCommitCompleted: Processing commit on main thread, windowId:" << m_windowId.load()
             << "m_nextSeek:" << m_nextSeek;

    m_commitPending = false;

    if (m_hasPendingClips) {
        // A setClips() that arrived while this commit was in flight was held
        // back; GES has now confirmed the commit, so the graph is safe to
        // rebuild. That setClips() runs its own full commit cycle and will
        // emit timelineReady() from its own onCommitCompleted(), so this
        // now-superseded cycle's seek/refresh/ready work is skipped on
        // purpose. m_nextSeek is intentionally left untouched - setClips()
        // re-samples it from the current m_position.
        // In READY nothing prerolls after this commit, so no ASYNC_DONE will
        // end its watchdog: the list would wait the 5 s out.
        GstState cur = GST_STATE_NULL, pend = GST_STATE_VOID_PENDING;
        if (m_pipeline) gst_element_get_state(GST_ELEMENT(m_pipeline), &cur, &pend, 0);
        if (cur < GST_STATE_PAUSED && pend == GST_STATE_VOID_PENDING) removeAsyncTimeout();
        applyPendingClips();
        // The held back list may need nothing of its own (the same one again):
        // then this cycle is the one that ends the rebuild.
        if (m_commitPending || m_commitInFlight || m_hasPendingClips || m_hasAssetWaitClips) return;
    }

    // Live edits made while this live commit was in flight: one follow-up
    // commit applies them all. The refresh / queued seek wait for ITS
    // "commited" (or ASYNC_DONE issues it when an async op is busy).
    if (m_commitWanted && !wasFull) {
        if (!isBusyAsync()) issueCommit(CommitKind::Live, "coalesced follow-up");
        return;
    }

    const bool liveRefresh = m_refreshSeekAfterCommit;
    m_refreshSeekAfterCommit = false;

    if (m_pipeline && !hasLiveClips()) {
        // Emptied (or not filled yet): no ASYNC_DONE will follow this commit,
        // so its watchdog ends here and no seek waits for one.
        qDebug() << "onCommitCompleted: timeline is empty - nothing to preroll";
        removeAsyncTimeout();
        if (videoOutputReady()) refreshVideo();
        if (m_nextSeek > 0) m_restoreAfterQuiesce = true;
        m_nextSeek = -1;
        m_nextSeekScrub = false;
        m_isSeeking = false;
    } else if (videoOutputReady() && m_pipeline) {
        GstState current, pending;
        gst_element_get_state(GST_ELEMENT(m_pipeline), &current, &pending, 0);

        if (current < GST_STATE_PAUSED && pending < GST_STATE_PAUSED) {
            // Pipeline alszik, ébresztjük fel
            qDebug() << "onCommitCompleted: Pipeline is dormant, waking up to PAUSED";

            addAsyncTimeout("onCommitCompleted: waking up", 5);
            GstStateChangeReturn ret = gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_PAUSED);
            if (ret == GST_STATE_CHANGE_FAILURE) {
                qWarning() << "Failed to set pipeline to PAUSED after commit";
                removeAsyncTimeout();
            } else {
                qDebug() << "Pipeline set to PAUSED, waiting for ASYNC_DONE";
                // Az ASYNC_DONE fogja végrehajtani a m_nextSeek-et
            }
        } else {
            // Már fut, frissítjük a nézetet és seek-elünk
            qDebug() << "onCommitCompleted: Pipeline active (state" << current << "), refreshing view";
            refreshVideo();

            // A live effect toggle while paused: its commit changed the
            // composition but nothing pulls a frame - refresh at the current
            // position (commitTrackActivation() could only queue this when
            // it was not deferred).
            if (liveRefresh && !m_playing && m_nextSeek < 0 && m_totalDuration > 0) m_nextSeek = m_position;

            // Pitivi pattern: ha van elhalasztott seek, hajtsuk végre
            // Ez kiváltja az ASYNC_DONE-t, ami frissíti a pozíciót
            if (m_nextSeek >= 0) {
                qDebug() << "onCommitCompleted: Performing seek to" << m_nextSeek;
                qint64 seekPos = m_nextSeek;
                // Still on its way up to PAUSED (a full rebuild came from
                // READY): a seek sent now is lost - the sinks preroll with the
                // start of the timeline and its end never comes. As in
                // seekImpl(), the ASYNC_DONE of the preroll runs it.
                const bool waitForPreroll = current < GST_STATE_PAUSED;
                m_nextSeek = waitForPreroll ? seekPos : -1;
                if (waitForPreroll) m_nextSeekFast = false;

                // This is a real seek on the live pipeline, so it needs
                // the exact same DR/seek bookkeeping seek() itself does -
                // otherwise onPositionTimer keeps blending stale pipeline
                // positions during the flush, and the resulting
                // ASYNC_DONE gets misclassified as "not a seek" (emits
                // emitPosition() instead of skipping it), reproducing the
                // keyframe-snap flash this bookkeeping exists to avoid.
                m_position = seekPos;
                drResetAnchor(seekPos);
                m_drLastPipelinePos = -1;
                m_isSeeking = true;
                m_skipSmoothingTicks = 0;
                emit positionChanged();

                addAsyncTimeout("onCommitCompleted seek", waitForPreroll ? 5 : 3);
                GstSeekFlags flags = (GstSeekFlags)(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE);
                if (waitForPreroll) {
                    qDebug() << "onCommitCompleted: not prerolled yet - ASYNC_DONE runs the seek";
                    m_sentSeek = GST_SEQNUM_INVALID;
                } else if (!sendSeek(seekPos, flags, false)) {
                    ++m_seekFailures;
                    qWarning() << "onCommitCompleted: seek failed";
                    removeAsyncTimeout();
                    drInvalidate();
                }
            }
        }
    } else {
        qDebug() << "onCommitCompleted: Skipping state change (video output not ready yet, or no pipeline)";
    }

    if (m_hasAssetWaitClips) {
        // A clip list is parked by setClips()'s asset gate (waiting for the
        // AssetLoader): it will run its own full commit cycle and emit
        // timelineReady() itself (abortMediaLoad() emits it for the abort
        // case), so ready/reloading/resume-play are left for that cycle.
        // The wake-up/seek work above still ran: loading can take
        // arbitrarily long, and a dormant pipeline would leave the seek
        // watchdogs looping.
        qDebug() << "onCommitCompleted: a clip list is waiting for media loading - not signalling ready yet";
        // An empty composition never prerolls, and loading can take
        // arbitrarily long: disarm the preroll watchdog the rebuild armed so it
        // cannot report a bogus "pipeline did not start" while we wait. The
        // parked list's own rebuild re-arms it.
        stopPrerollWatchdog();
        m_awaitingPreroll = false;
        return;
    }

    if (m_reloadingAssets) {
        m_reloadingAssets = false;
        emit reloadingAssetsChanged();
        // Rebuilt, but not yet known to be playable: the first ASYNC_DONE
        // (preroll) disarms the watchdog started with the rebuild.
        m_awaitingPreroll = true;
    }

    qDebug() << "Emitting timelineReady signal";
    emit timelineReady();
    // An empty composition never prerolls - nothing more to wait for.
    if (m_lastAppliedClips.isEmpty()) emit previewReady();

    if (m_resumePlayAfterDecoderChange) {
        m_resumePlayAfterDecoderChange = false;
        qDebug() << "onCommitCompleted: resuming playback after decoder rebuild";
        play();
    } else if (m_playRequestedAfterCommit) {
        m_playRequestedAfterCommit = false;
        qDebug() << "onCommitCompleted: starting playback requested while commit was pending";
        play();
    }

    // A track hide/unhide that arrived while this commit was in flight was
    // parked in m_commitWanted (commitTrackActivation()). ASYNC_DONE also
    // services it, but during playback a commit often produces none, which
    // left the toggle unapplied until some later seek.
    // (issueCommit() clears m_commitWanted.)
    if (m_commitWanted && !m_commitInFlight) {
        qDebug() << "onCommitCompleted: performing commit deferred during the previous one";
        commitTrackActivation();   // re-defers itself if the pipeline is busy
    }
}

// =============================================================================
// Pitivi-style async state management
// =============================================================================

void TimelineEngine::addAsyncTimeout(const char* reason, int timeoutSec)
{
    removeAsyncTimeout();
    qDebug() << "addAsyncTimeout:" << reason << "timeout:" << timeoutSec << "sec";
    m_asyncGl.start();
    m_asyncTimeoutId = g_timeout_add_seconds(timeoutSec, asyncTimeoutCallback, this);
}

void TimelineEngine::addAsyncTimeoutMs(const char* reason, int timeoutMs)
{
    removeAsyncTimeout();
    qDebug() << "addAsyncTimeoutMs:" << reason << "timeout:" << timeoutMs << "ms";
    m_asyncGl.start();
    m_asyncTimeoutId = g_timeout_add(timeoutMs, asyncTimeoutCallback, this);
}

void TimelineEngine::removeAsyncTimeout()
{
    if (m_asyncTimeoutId != 0) {
        g_source_remove(m_asyncTimeoutId);
        m_asyncTimeoutId = 0;
        qDebug() << "removeAsyncTimeout: Async timeout removed";
    }
}

gboolean TimelineEngine::asyncTimeoutCallback(gpointer data)
{
    TimelineEngine *engine = static_cast<TimelineEngine*>(data);
    if (engine->m_asyncGl.stillWorking()) {
        // Slow, not stuck: a shader is being compiled. Interfering would only
        // throw the playhead back.
        qDebug() << "asyncTimeoutCallback: GL thread is still working - waiting on";
        engine->m_asyncTimeoutId = g_timeout_add(GlWorkload::kStepMs, asyncTimeoutCallback, engine);
        return G_SOURCE_REMOVE;
    }
    qWarning() << "Async operation timed out! Pipeline may be stuck." << "running seek" << engine->m_sentSeek
               << (engine->m_pipeline ? sinkSeeks(GST_ELEMENT(engine->m_pipeline)) : QString())
               << (engine->m_pipeline ? unsettled(GST_ELEMENT(engine->m_pipeline)) : QString());
    ++engine->m_asyncTimeouts;
    engine->m_asyncTimeoutId = 0;
    engine->m_restoreAfterQuiesce = false;

    // Recovery: Reset async state so we don't stay stuck. A seek waiting
    // for an in-flight commit is not the stuck operation - keep it.
    if (!engine->m_commitInFlight) engine->m_nextSeek = -1;

    bool wasSeeking = engine->m_isSeeking;

    // A commit whose confirmation never came, with a clip list waiting
    // behind it: that list's full teardown runs below. The commit may still
    // be in flight on a streaming thread, so the pipeline goes to READY
    // first (quiesceToReady()), and the seek/commit recovery steps below are
    // skipped - the rebuild commits and restores the position itself.
    const bool forcedTeardown = engine->m_commitPending && engine->m_hasPendingClips
                                && !engine->m_playing;

    // drInvalidate() clears m_isSeeking/m_drActive/m_drLastPipelinePos/
    // m_skipSmoothingTicks. Without this, a seek whose ASYNC_DONE never
    // arrives (the exact case this timeout exists for) would leave
    // m_isSeeking stuck true forever - onPositionTimer unconditionally
    // skips position updates while it's set, so the playhead would freeze
    // for the rest of the session.
    engine->drInvalidate();

    // A seek that never got ASYNC_DONE can leave the pipeline wedged
    // mid-flush (confirmed live: a seek landing past the last
    // decodable frame of a clip's source never prerolls - see
    // TODO.txt's mpegpsdemux dead-zone notes). Without recovery here,
    // every subsequent seek keeps landing on the same wedged state and
    // times out again too - one bad target turns into a cascade of
    // repeated freezes for the rest of a drag/scrub gesture. Re-seek
    // to m_lastGoodSeekMs - the last position a seek actually
    // confirmed via ASYNC_DONE - which is known-playable and pulls the
    // pipeline away from whatever position just failed (measured
    // live: this recovers in single-digit milliseconds). Falls back to
    // just re-asserting PAUSED (the same idempotent resync used
    // elsewhere in this file, e.g. "seek: waking up pipeline") only
    // when there's no known-good position yet to return to.
    // Capped: if the "last good" position itself no longer prerolls (the
    // timeline changed under it), re-seeking there would just time out
    // again, forever - after kMaxSeekRecoveries consecutive attempts fall
    // back to the plain PAUSED resync. A seek ASYNC_DONE resets the count.
    static constexpr int kMaxSeekRecoveries = 2;
    if (wasSeeking && engine->m_pipeline && !forcedTeardown) {
        if (engine->m_lastGoodSeekMs >= 0 && engine->m_seekRecoveryAttempts < kMaxSeekRecoveries) {
            ++engine->m_seekRecoveryAttempts;
            qDebug() << "asyncTimeoutCallback: seek never completed - recovering to last known-good position"
                      << engine->m_lastGoodSeekMs << "(attempt" << engine->m_seekRecoveryAttempts << ")";
            engine->seekImpl(engine->m_lastGoodSeekMs, false, false);
        } else {
            if (engine->videoOutputReady()) {
                qDebug() << "asyncTimeoutCallback: seek never completed - forcing pipeline resync to PAUSED";
                gst_element_set_state(GST_ELEMENT(engine->m_pipeline), GST_STATE_PAUSED);
            } else {
                // PAUSED without a video sink would make GES autoplug its own
                // (stray window) - leave the pipeline parked.
                qDebug() << "asyncTimeoutCallback: seek never completed - video output not ready, not resyncing to PAUSED";
            }
        }
    }

    // A deferred commit must not simply be discarded here - retry it now
    // instead of silently dropping an edit that's already been applied to
    // the GES object graph (the UI would otherwise show a change the
    // pipeline never actually committed).
    if (engine->m_commitWanted && engine->m_timeline && !forcedTeardown && !engine->m_commitInFlight) {
        qDebug() << "asyncTimeoutCallback: retrying deferred commit instead of dropping it";
        engine->addAsyncTimeout("deferred commit (retry after timeout)", 3);
        engine->issueCommit(engine->m_commitPending ? CommitKind::Full : CommitKind::Live,
                            "deferred (retry after timeout)");
    }

    // A decoder-rebuild's pending "resume playback" intent must not
    // survive an aborted rebuild - otherwise it can fire play() later on
    // a completely unrelated edit.
    engine->m_resumePlayAfterDecoderChange = false;
    engine->m_playRequestedAfterCommit = false;

    // If a commit was pending, complete it anyway so UI can proceed
    if (engine->m_commitPending) {
        qDebug() << "asyncTimeoutCallback: Commit was pending, emitting timelineReady for recovery";
        if (forcedTeardown) {
            engine->quiesceToReady("forced replay after commit watchdog");
            engine->m_commitWanted = false;   // the replayed rebuild commits everything
        }
        engine->m_commitPending = false;
        emit engine->timelineReady();
    }

    // A clip list deferred while waiting for that commit must not be
    // dropped on the floor - the QML model would then permanently disagree
    // with what the engine actually has. Safe to call from this GLib
    // timeout: m_asyncTimeoutId is already zeroed above, so the nested
    // addAsyncTimeout()/removeAsyncTimeout() inside the replayed setClips()
    // won't g_source_remove() the currently-executing source.
    engine->applyPendingClips();

    return FALSE;  // Ne ismétlődjön
}

void TimelineEngine::applyPendingClips()
{
    if (!m_hasPendingClips) return;
    m_hasPendingClips = false;
    m_pendingClipsTimer->stop();
    // Copy out BEFORE clearing the member: setClips() takes a
    // const QVariantList&, so passing m_pendingClips directly would hand
    // it a reference to the very member being cleared.
    const QVariantList pending = m_pendingClips;
    m_pendingClips.clear();
    qDebug() << "applyPendingClips: replaying deferred clip list with"
             << pending.size() << "clips";
    setClips(pending);
}

bool TimelineEngine::quiesceToReady(const char *reason)
{
    if (!m_pipeline) return false;
    GstState cur = GST_STATE_NULL, pend = GST_STATE_VOID_PENDING;
    gst_element_get_state(GST_ELEMENT(m_pipeline), &cur, &pend, 0);
    if (cur < GST_STATE_PAUSED && pend == GST_STATE_VOID_PENDING) return false;   // nothing streaming
    qWarning() << "quiesceToReady:" << reason << "- state" << cur << "pending" << pend << "-> READY";
    removeAsyncTimeout();
    drInvalidate();
    if (gst_element_set_state(GST_ELEMENT(m_pipeline), GST_STATE_READY) == GST_STATE_CHANGE_FAILURE) {
        qWarning() << "quiesceToReady: READY failed";
        return false;
    }
    m_restoreAfterQuiesce = true;
    abandonInFlightCommitAfterReady("quiesceToReady");
    return true;
}

// PAUSED -> READY drops nle's queued update actions (the in-flight commit's
// "commited" will not come). The replayed rebuild / next commit commits
// everything, so mark one as wanted.
void TimelineEngine::abandonInFlightCommitAfterReady(const char *where)
{
    m_sentSeek = GST_SEQNUM_INVALID;   // nor will the end of a running seek
    if (!m_commitInFlight) return;
    qWarning() << where << ": abandoning in-flight commit #" << m_commitsIssued;
    m_lastEndedCommitSerial = m_commitsIssued;
    m_commitInFlight = false;
    m_commitWatchdog->stop();
    m_commitWanted = true;
}

bool TimelineEngine::issueCommit(CommitKind kind, const char *reason)
{
    if (!m_timeline) return false;
    if (m_commitInFlight) {                       // must not happen: coalesce instead of overlapping
        qWarning() << "issueCommit:" << reason << "while commit #" << m_commitsIssued << "in flight - coalescing";
        m_commitWanted = true;
        ++m_commitsCoalesced;
        return false;
    }
    if (m_commitedSignalId == 0)                  // a track-state commit can precede the first setClips
        m_commitedSignalId = g_signal_connect(m_timeline, "commited", G_CALLBACK(onTimelineCommited), this);
    // Every flag is set BEFORE ges_timeline_commit(): with no tracks it can
    // emit "commited" synchronously (delivered through a queued slot).
    m_commitWanted = false;
    m_commitInFlight = true;
    m_inFlightKind = kind;
    ++m_commitsIssued;
    m_commitClock.start();
    m_commitGl.start();
    m_commitWatchdog->start(kind == CommitKind::Full ? m_commitWatchdogFullMs : m_commitWatchdogLiveMs);
    qDebug() << "COMMIT issue #" << m_commitsIssued << (kind == CommitKind::Full ? "full" : "live") << reason;
    GlDisplay::prefer(m_glSinkElement);
    const gboolean ok = ges_timeline_commit(m_timeline);
    if (!ok)
        qWarning() << "COMMIT #" << m_commitsIssued
                   << "ges_timeline_commit returned FALSE - still waiting for commited (watchdog covers)";
    return ok;
}

void TimelineEngine::onCommitWatchdog()
{
    if (!m_commitInFlight) return;
    if (m_commitGl.stillWorking()) {
        qDebug() << "COMMIT watchdog: GL thread is still working - waiting on";
        m_commitWatchdog->start(GlWorkload::kStepMs);
        return;
    }
    ++m_commitsTimedOut;
    qWarning() << "COMMIT watchdog: #" << m_commitsIssued << "no commited after" << m_commitClock.elapsed()
               << "ms (superseded NLE update?) - treating as landed";
    // The commit's values were already pushed by _commit_all_values and by
    // whatever update superseded it, so continuing is safe.
    m_completingFromWatchdog = true;
    onCommitCompleted(reinterpret_cast<quint64>(m_timeline));
    m_completingFromWatchdog = false;
}

QVariantMap TimelineEngine::commitStats() const
{
    QVariantMap m;
    m.insert("issued", (qulonglong)m_commitsIssued);
    m.insert("landed", (qulonglong)m_commitsLanded);
    m.insert("timedOut", (qulonglong)m_commitsTimedOut);
    m.insert("coalesced", (qulonglong)m_commitsCoalesced);
    m.insert("stray", (qulonglong)m_strayCommited);
    m.insert("seekFailures", (qulonglong)m_seekFailures);
    m.insert("asyncTimeouts", (qulonglong)m_asyncTimeouts);
    // setClips() outcomes since start: full teardown + rebuild, incremental
    // fast path (add/remove/trim/track), in-place effect update.
    m.insert("fullRebuilds", (qulonglong)m_fullRebuilds);
    m.insert("fastPathUpdates", (qulonglong)m_fastPathUpdates);
    m.insert("liveEffectUpdates", (qulonglong)m_liveEffectUpdates);
    // a clip list held back until the pipeline is ready is not done either
    m.insert("inFlight", m_commitInFlight || m_hasPendingClips);
    m.insert("wanted", m_commitWanted);
    return m;
}

QVariantMap TimelineEngine::retainStats(bool details) const
{
    QVariantMap m;
    m.insert("held", (qulonglong)m_retainedSources.size());
    m.insert("retainedTotal", (qulonglong)m_retainedTotal);
    m.insert("releasedTotal", (qulonglong)m_releasedTotal);
    m.insert("disposed", (qulonglong)s_retainedDisposed.load(std::memory_order_relaxed));
    m.insert("peak", (qulonglong)m_retainedPeak);
    m.insert("stuckWarnings", (qulonglong)m_retainStuckWarnings);
    m.insert("enabled", m_retainSources);
    m.insert("lastEndedCommitSerial", (qulonglong)m_lastEndedCommitSerial);
    if (details) {
        QVariantList entries;
        const qint64 now = m_retainClock.elapsed();
        for (const RetainedSource &e : m_retainedSources) {
            QString reason;
            const bool idle = nleTreeIdle(e.nleobject, &reason);
            QVariantMap em;
            em.insert("name", QString::fromUtf8(GES_TIMELINE_ELEMENT_NAME(e.element)));
            em.insert("ageMs", now - e.sinceMs);
            em.insert("commitSerial", (qulonglong)e.commitSerial);
            em.insert("idle", idle);
            em.insert("reason", reason);
            entries.append(em);
        }
        m.insert("entries", entries);
    }
    return m;
}

QVariantMap TimelineEngine::nestedStats() const
{
    QVariantList widths;
    for (int w : NestedSource::outputWidths(m_nestedPreview)) widths << w;
    return {{"alive", NestedSource::aliveCount()}, {"widths", widths}};
}

// TODO(remove-when-fixed-upstream): GES use-after-free workaround (verified on
// GStreamer/GES 1.28.8). Remove the whole keep-alive once a GES release fixes
// the pad-added / no-more-pads handler lifetime in ges-source.c; see the
// removal checklist in TimelineEngine.h above struct RetainedSource.
void TimelineEngine::retainClipSources(GESClip *clip)
{
    if (!m_retainSources || !clip) return;
    GList *children = ges_container_get_children(GES_CONTAINER(clip), FALSE);   // transfer full
    int added = 0;
    for (GList *l = children; l; l = l->next) {
        if (!GES_IS_SOURCE(l->data)) continue;
        GESTrackElement *child = GES_TRACK_ELEMENT(l->data);
        GstElement *nle = ges_track_element_get_nleobject(child);              // transfer none
        if (!nle) continue;
        bool dup = false;
        for (const RetainedSource &e : m_retainedSources)
            if (e.element == child) { dup = true; break; }
        if (dup) continue;
        // THE keep-alive ref: dropped only in sweepRetainedSources().
        g_object_ref(child);
        g_object_weak_ref(G_OBJECT(child), onRetainedDisposed, nullptr);
        RetainedSource e;
        e.element = child;
        e.nleobject = nle;
        e.commitSerial = m_commitsIssued;
        e.sinceMs = m_retainClock.elapsed();
        m_retainedSources.append(e);
        ++m_retainedTotal;
        ++added;
        if (m_retainDebug) {
            // Diagnostics only COUNT handlers - nothing is disconnected.
            int withHandler = 0;
            const guint padAddedId = g_signal_lookup("pad-added", GST_TYPE_ELEMENT);
            auto countIn = [&](GstElement *el) {
                if (g_signal_handler_find(el, GSignalMatchType(G_SIGNAL_MATCH_ID | G_SIGNAL_MATCH_DATA),
                                          padAddedId, 0, nullptr, nullptr, child) != 0)
                    ++withHandler;
            };
            countIn(nle);
            if (GST_IS_BIN(nle)) {
                GstIterator *it = gst_bin_iterate_recurse(GST_BIN(nle));
                GValue item = G_VALUE_INIT;
                bool done = false;
                while (!done) {
                    switch (gst_iterator_next(it, &item)) {
                    case GST_ITERATOR_OK: countIn(GST_ELEMENT(g_value_get_object(&item))); g_value_reset(&item); break;
                    case GST_ITERATOR_RESYNC: gst_iterator_resync(it); withHandler = 0; countIn(nle); break;
                    default: done = true; break;
                    }
                }
                g_value_unset(&item);
                gst_iterator_free(it);
            }
            qDebug().noquote() << "RETAIN: +" << GES_TIMELINE_ELEMENT_NAME(child)
                               << G_OBJECT_TYPE_NAME(child)
                               << "ref_count" << G_OBJECT(child)->ref_count
                               << "pad-added handlers(data==source)" << withHandler
                               << "commit#" << m_commitsIssued;
        }
    }
    g_list_free_full(children, gst_object_unref);
    if (added) {
        m_retainedPeak = std::max<quint64>(m_retainedPeak, (quint64)m_retainedSources.size());
        if (!m_retainSweepTimer->isActive()) m_retainSweepTimer->start();
    }
}

void TimelineEngine::removeClipFromLayer(GESLayer *layer, GESClip *clip)
{
    retainClipSources(clip);       // BEFORE the removal drops GES's own refs
    ges_layer_remove_clip(layer, clip);
}

void TimelineEngine::sweepRetainedSources(const char *why, bool force)
{
    if (m_retainedSources.isEmpty()) return;
    int released = 0;
    const qint64 now = m_retainClock.elapsed();
    for (int i = m_retainedSources.size() - 1; i >= 0; --i) {
        RetainedSource &e = m_retainedSources[i];
        const bool commitPassed = m_lastEndedCommitSerial > e.commitSerial;
        QString reason;
        const bool idle = nleTreeIdle(e.nleobject, &reason);
        if (force || (commitPassed && idle)) {
            GESTrackElement *el = e.element;
            const QByteArray name = QByteArray(GES_TIMELINE_ELEMENT_NAME(el) ? GES_TIMELINE_ELEMENT_NAME(el) : "?");
            m_retainedSources.removeAt(i);          // entry first, then the ref
            if (force && !idle)
                qWarning().noquote() << "RETAIN: force-released" << name << "while not idle (" << reason << ")";
            if (m_retainDebug)
                qDebug().noquote() << "RETAIN: -" << name << "ref_count before release" << G_OBJECT(el)->ref_count;
            g_object_unref(el);
            ++m_releasedTotal;
            ++released;
        } else if (commitPassed && !e.warned && now - e.sinceMs > 30000) {
            qWarning().noquote() << "RETAIN:" << GES_TIMELINE_ELEMENT_NAME(e.element)
                                 << "still not idle 30 s after its commit (" << reason << ")";
            e.warned = true;
            ++m_retainStuckWarnings;
        }
    }
    const int kept = m_retainedSources.size();
    if (released > 0 || (kept > 0 && qstrcmp(why, "timer") != 0))
        qDebug().noquote() << "RETAIN sweep (" << why << "): released" << released << ", kept" << kept
                           << ", held" << m_retainedSources.size()
                           << ", total retained" << m_retainedTotal << "released" << m_releasedTotal
                           << "disposed" << s_retainedDisposed.load(std::memory_order_relaxed);
    if (!m_retainedSources.isEmpty() && !force && m_retainSweepTimer) m_retainSweepTimer->start();
}

void TimelineEngine::resetPlaybackStateForForcedStop()
{
    removeAsyncTimeout();
    drInvalidate();
    m_restoreAfterQuiesce = false;
    if (m_scrub) m_scrub->disarm();
    if (m_playing) {
        m_playing = false;
        m_positionTimer->stop();
        emit playingChanged();
    }
}

void TimelineEngine::emitPosition()
{
    // Pitivi pattern: ASYNC_DONE után frissíti a pozíciót
    if (!m_pipeline) return;

    gint64 pos = 0;
    if (gst_element_query_position(GST_ELEMENT(m_pipeline), GST_FORMAT_TIME, &pos)) {
        qint64 newPos = pos / GST_MSECOND;
        if (newPos >= 0) {
            m_position = newPos;
            emit positionChanged();
            qDebug() << "emitPosition: Position updated to" << m_position << "ms";
        }
    }
}

// =============================================================================
// Dead-reckoning playhead smoothing
// =============================================================================

void TimelineEngine::drResetAnchor(double posMs)
{
    m_drAnchorPos = posMs;
    m_drAnchorTimeMs = drClockMs();
    m_drActive = true;
}

void TimelineEngine::drInvalidate()
{
    m_drActive = false;
    m_drLastPipelinePos = -1;
    m_isSeeking = false;
    m_sentSeek = GST_SEQNUM_INVALID;
    m_skipSmoothingTicks = 0;
}

double TimelineEngine::drExpectedPosition() const
{
    if (!m_drActive) return m_position;
    return m_drAnchorPos + (drClockMs() - m_drAnchorTimeMs);  // rate = 1.0x
}

// =============================================================================
// Dynamic layer management
// =============================================================================

GESTrack *TimelineEngine::gesTrackOfType(GESTrackType type) const
{
    if (!m_timeline) return nullptr;
    GESTrack *found = nullptr;
    GList *tracks = ges_timeline_get_tracks(m_timeline);
    for (GList *t = tracks; t; t = t->next) {
        GESTrack *tr = GES_TRACK(t->data);
        if (tr->type == type) { found = tr; break; }
    }
    // The list holds a ref per track; the TIMELINE still owns every one
    // of them, so the borrowed pointer stays valid after this - same
    // pattern createPipeline() already uses when it sets "mixing".
    g_list_free_full(tracks, gst_object_unref);
    return found;
}

bool TimelineEngine::layerAudioInactive(const QString &trackId) const
{
    GESLayer *layer = m_layers.value(trackId, nullptr);
    GESTrack *at = gesTrackOfType(GES_TRACK_TYPE_AUDIO);
    if (!layer || !at || !trackId.startsWith(QLatin1Char('A'))) return false;
    return !ges_layer_get_active_for_track(layer, at);
}

void TimelineEngine::applyTrackActivation(const QString &trackId)
{
    GESLayer *layer = m_layers.value(trackId, nullptr);
    if (!layer) return;

    // Track id naming is the same convention ensureLayers() already
    // relies on for layer ordering: "V<n>" = video row, "A<n>" = audio row.
    const bool isVideo = trackId.startsWith(QLatin1Char('V'));
    const bool isAudio = trackId.startsWith(QLatin1Char('A'));
    if (!isVideo && !isAudio) return;

    GESTrack *track = gesTrackOfType(isVideo ? GES_TRACK_TYPE_VIDEO : GES_TRACK_TYPE_AUDIO);
    if (!track) return;

    // Audio rows are NEVER deactivated: a deactivated layer leaves its
    // clips' effect chains without a source in the NLE composition, and
    // with >= 2 top effects (every audio clip has the hidden pan + meter
    // pair) GStreamer fails with "NleComposition structure is not valid"
    // and the audio dies. Audio mute is done at the source instead, via
    // a (near-)zero source volume in applyTrackVolume().
    const bool active = isVideo ? !m_hiddenVideoTracks.contains(TrackBetween::sourceTrack(trackId)) : true;

    // Restricted to this ONE track on purpose: passing NULL would mean
    // "all tracks", which would couple a video row's hide to the audio
    // of any combined A/V clip that happened to live on the same layer.
    GList *one = g_list_append(nullptr, track);
    // A hidden layer has to be pushed through an active -> inactive
    // TRANSITION every time, not just set to "inactive" again. GES only
    // propagates a layer's activeness to its track elements (sources AND
    // top effects) from the layer's "active-changed" signal, or for the
    // children a clip already has when ges_layer_add_asset() adds it. The
    // clip effects (ClipEffects::applyToClip) are added AFTER the clip is
    // in the layer, so on a rebuild of an already-hidden layer they keep
    // their default layer-active = TRUE while the source is inactive: the
    // orphaned effect then processes the track below it (a brightness 0
    // turns the visible track black), or, with no input left for it, the
    // composition fails with "NleComposition structure is not valid" and
    // the preview stops. Setting the same value again emits nothing, so
    // re-activate first; nothing is committed in between, so the
    // intermediate state never reaches the NLE composition.
    if (!active && !ges_layer_get_active_for_track(layer, track))
        ges_layer_set_active_for_tracks(layer, TRUE, one);
    gboolean ok = ges_layer_set_active_for_tracks(layer, active ? TRUE : FALSE, one);
    g_list_free(one);

    qDebug() << "applyTrackActivation:" << trackId
             << (isVideo ? "video" : "audio") << "active:" << active
             << "result:" << ok;
}

void TimelineEngine::reapplyAllTrackActivations()
{
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it)
        applyTrackActivation(it.key());
}

// Source volume of a muted audio track, see applyTrackVolume().
static constexpr double kMutedSourceVolume = 1e-6;

void TimelineEngine::applyTrackVolume(const QString &trackId)
{
    if (!trackId.startsWith(QLatin1Char('A'))) return;
    GESLayer *layer = m_layers.value(trackId, nullptr);
    if (!layer) return;
    // A muted track is NOT set to volume 0 / mute=true: GstVolume then flags
    // every buffer as GAP, and when every input of the audio mixer is GAP
    // (nothing audible at the playhead, e.g. a hole on the only unmuted
    // audio track) the audio path misbehaves as soon as real audio starts -
    // the position races through the next clips and the playhead stalls.
    // A level this low (-120 dB) is still real (non-GAP) data and inaudible.
    const double vol = m_mutedAudioTracks.contains(trackId)
        ? kMutedSourceVolume
        : qBound(0.0, m_trackVolumes.value(trackId, 1.0), 4.0);

    GList *clips = ges_layer_get_clips(layer);            // list of new refs
    for (GList *c = clips; c; c = c->next) {
        GESClip *clip = GES_CLIP(c->data);
        // Returns a new list of new refs. NULL track = any track.
        GList *elems = ges_clip_find_track_elements(clip, NULL, GES_TRACK_TYPE_AUDIO, GES_TYPE_AUDIO_SOURCE);
        for (GList *e = elems; e; e = e->next) {
            ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(e->data),
                                                      "volume", vol, "mute", FALSE, NULL);
        }
        g_list_free_full(elems, gst_object_unref);
    }
    g_list_free_full(clips, gst_object_unref);
}

void TimelineEngine::reapplyAllTrackVolumes()
{
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it)
        applyTrackVolume(it.key());
}

void TimelineEngine::setTrackVolume(const QString &trackId, double volume)
{
    volume = qBound(0.0, volume, 4.0);
    if (qFuzzyCompare(1.0 + m_trackVolumes.value(trackId, 1.0), 1.0 + volume)) return;
    m_trackVolumes.insert(trackId, volume);
    applyTrackVolume(trackId);
}

QVariantList TimelineEngine::trackMuteDebug(const QString &trackId) const
{
    QVariantList out;
    GESLayer *layer = m_layers.value(trackId, nullptr);
    if (!layer) return out;
    GList *clips = ges_layer_get_clips(layer);
    for (GList *c = clips; c; c = c->next) {
        GESClip *clip = GES_CLIP(c->data);
        GList *elems = ges_clip_find_track_elements(clip, NULL, GES_TRACK_TYPE_AUDIO, GES_TYPE_AUDIO_SOURCE);
        for (GList *e = elems; e; e = e->next) {
            gdouble v = 1.0;
            ges_timeline_element_get_child_properties(GES_TIMELINE_ELEMENT(e->data), "volume", &v, NULL);
            out.append(v <= kMutedSourceVolume * 2);
        }
        g_list_free_full(elems, gst_object_unref);
    }
    g_list_free_full(clips, gst_object_unref);
    return out;
}

double TimelineEngine::sourceDurationSeconds(const QString &path) const
{
    QString p = path;
    if (p.startsWith("file://")) p = p.mid(7);
    GESAsset *a = m_assetCache.value(p, nullptr);          // cache keeps its own ref
    if (!a || !GES_IS_URI_CLIP_ASSET(a)) return -1.0;
    GESUriClipAsset *ua = GES_URI_CLIP_ASSET(a);
    if (ges_uri_clip_asset_is_image(ua)) return std::numeric_limits<double>::infinity();
    GstClockTime d = ges_uri_clip_asset_get_max_duration(ua);
    if (!GST_CLOCK_TIME_IS_VALID(d) || d == 0) d = ges_uri_clip_asset_get_duration(ua);
    if (!GST_CLOCK_TIME_IS_VALID(d) || d == 0) return -1.0;
    return (double)d / GST_SECOND;
}

QVariantList TimelineEngine::gesLayoutDebug() const
{
    QVariantList out;
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it) {
        GList *clips = ges_layer_get_clips(it.value());   // new refs
        for (GList *c = clips; c; c = c->next) {
            GESTimelineElement *e = GES_TIMELINE_ELEMENT(c->data);
            QVariantMap m;
            m["layer"] = it.key();
            m["kind"] = GES_IS_TRANSITION_CLIP(c->data) ? "transition" : "clip";
            m["start"] = (double)GES_TIMELINE_ELEMENT_START(e) / GST_SECOND;
            m["inpoint"] = (double)GES_TIMELINE_ELEMENT_INPOINT(e) / GST_SECOND;
            m["duration"] = (double)GES_TIMELINE_ELEMENT_DURATION(e) / GST_SECOND;
            m["startNs"] = (qlonglong)GES_TIMELINE_ELEMENT_START(e);
            m["inpointNs"] = (qlonglong)GES_TIMELINE_ELEMENT_INPOINT(e);
            m["durationNs"] = (qlonglong)GES_TIMELINE_ELEMENT_DURATION(e);
            out.append(m);
        }
        g_list_free_full(clips, gst_object_unref);
    }
    std::sort(out.begin(), out.end(), [](const QVariant &a, const QVariant &b) {
        const QVariantMap x = a.toMap(), y = b.toMap();
        if (x["layer"].toString() != y["layer"].toString()) return x["layer"].toString() < y["layer"].toString();
        return x["start"].toDouble() < y["start"].toDouble();
    });
    return out;
}

QVariantList TimelineEngine::trackVolumeDebug(const QString &trackId) const
{
    QVariantList out;
    GESLayer *layer = m_layers.value(trackId, nullptr);
    if (!layer) return out;
    GList *clips = ges_layer_get_clips(layer);
    for (GList *c = clips; c; c = c->next) {
        GESClip *clip = GES_CLIP(c->data);
        GList *elems = ges_clip_find_track_elements(clip, NULL, GES_TRACK_TYPE_AUDIO, GES_TYPE_AUDIO_SOURCE);
        for (GList *e = elems; e; e = e->next) {
            gdouble v = 1.0;
            ges_timeline_element_get_child_properties(GES_TIMELINE_ELEMENT(e->data), "volume", &v, NULL);
            out.append(v);
        }
        g_list_free_full(elems, gst_object_unref);
    }
    g_list_free_full(clips, gst_object_unref);
    return out;
}

void TimelineEngine::applyTrackPan(const QString &trackId)
{
    if (!trackId.startsWith(QLatin1Char('A'))) return;
    GESLayer *layer = m_layers.value(trackId, nullptr);
    if (!layer) return;
    const gfloat pan = (gfloat) qBound(-1.0, m_trackPans.value(trackId, 0.0), 1.0);

    GList *clips = ges_layer_get_clips(layer);            // new refs
    for (GList *c = clips; c; c = c->next) {
        GESClip *clip = GES_CLIP(c->data);
        // ges_clip_get_top_effects() is (transfer full): every element is
        // a new reference, so the list has to be freed WITH unref (unlike
        // ClipEffects::findEffectById(), which only frees the container).
        GList *effects = ges_clip_get_top_effects(clip);
        for (GList *e = effects; e; e = e->next) {
            GESTimelineElement *el = GES_TIMELINE_ELEMENT(e->data);
            gboolean isPan = FALSE;
            if (!ges_meta_container_get_boolean(GES_META_CONTAINER(el), kPanMetaKey, &isPan)
                    || !isPan)
                continue;
            // "panorama" is a gfloat property (g_param_spec_float in
            // audiopanorama.c); GObject varargs collect a float from a double.
            ges_timeline_element_set_child_properties(el, "panorama", pan, NULL);
        }
        g_list_free_full(effects, gst_object_unref);
    }
    g_list_free_full(clips, gst_object_unref);
}

void TimelineEngine::reapplyAllTrackPans()
{
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it)
        applyTrackPan(it.key());
}

void TimelineEngine::setTrackPan(const QString &trackId, double pan)
{
    pan = qBound(-1.0, pan, 1.0);
    if (qFuzzyCompare(1.0 + m_trackPans.value(trackId, 0.0), 1.0 + pan)) return;
    m_trackPans.insert(trackId, pan);
    applyTrackPan(trackId);
}

QVariantList TimelineEngine::trackPanDebug(const QString &trackId) const
{
    QVariantList out;
    GESLayer *layer = m_layers.value(trackId, nullptr);
    if (!layer) return out;
    GList *clips = ges_layer_get_clips(layer);
    for (GList *c = clips; c; c = c->next) {
        GESClip *clip = GES_CLIP(c->data);
        GList *effects = ges_clip_get_top_effects(clip);   // transfer full
        for (GList *e = effects; e; e = e->next) {
            GESTimelineElement *el = GES_TIMELINE_ELEMENT(e->data);
            gboolean isPan = FALSE;
            if (!ges_meta_container_get_boolean(GES_META_CONTAINER(el), kPanMetaKey, &isPan)
                    || !isPan)
                continue;
            gfloat pan = 0.0f;
            ges_timeline_element_get_child_properties(el, "panorama", &pan, NULL);
            out.append((double) pan);
        }
        g_list_free_full(effects, gst_object_unref);
    }
    g_list_free_full(clips, gst_object_unref);
    return out;
}

void TimelineEngine::setMasterVolume(double volume)
{
    volume = qBound(0.0, volume, 4.0);
    m_masterVolume = volume;
    if (!m_pipeline) return;
    GstElement *af = nullptr;
    g_object_get(m_pipeline, "audio-filter", &af, nullptr);   // new ref or NULL
    if (!af) return;
    GstElement *mv = gst_bin_get_by_name(GST_BIN(af), "gcsmastervol");
    if (mv) { g_object_set(mv, "volume", volume, nullptr); gst_object_unref(mv); }
    gst_object_unref(af);
}

// A wipe's softness ("border") / direction ("invert") edited alone: set on the
// live transition element, no teardown. Anything else that differs between the
// two clip lists, or a transition it cannot find, returns false and the normal
// rebuild applies the values (addClipToGES()/setClips() pending list).
bool TimelineEngine::tryApplyLiveTransitionChanges(const QVariantList &clips)
{
    if (!m_pipeline || !m_timeline || !m_hasAppliedClips) return false;
    if (!(canvasFor(clips) == m_builtCanvas)) return false;
    if (clips.size() != m_lastAppliedClips.size()) return false;

    QVector<GesTransitions::PendingTransition> pending;
    QStringList cids;
    for (int i = 0; i < clips.size(); ++i) {
        QVariantMap a = m_lastAppliedClips[i].toMap();
        QVariantMap b = clips[i].toMap();
        const QVariant ba = a.take("transitionBorder"), bb = b.take("transitionBorder");
        const QVariant ia = a.take("transitionInvert"), ib = b.take("transitionInvert");
        if (a != b) return false;
        if (ba.toInt() == bb.toInt() && ia.toBool() == ib.toBool()) continue;
        // Only wipes have these parameters; for a dissolve the change is
        // inert and needs no GES write (it is remembered in the clip list).
        const QString cid = b.value("clipId").toString();
        if (cid.isEmpty() || !m_appliedClips.contains(cid)) return false;
        if (m_appliedClips.value(cid).value("wipeNick").toString() != wipeNickFor(b)) return false;
        if (wipeNickFor(b).isEmpty()) { cids.append(cid); continue; }
        const double endSec = b.value("startTime").toDouble() + b.value("durationSeconds").toDouble();
        pending.append({ b.value("trackId").toString(), TimeConv::secToNs(endSec), wipeNickFor(b),
                         (uint) qMax(0, bb.toInt()), ib.toBool() });
        cids.append(cid);
    }
    if (cids.isEmpty()) return false;
    if (!pending.isEmpty() && GesTransitions::applyTransitionParams(m_layers, pending) != pending.size()) {
        qWarning() << "setClips: live transition update failed - full rebuild";
        return false;
    }

    for (const QString &cid : std::as_const(cids)) {
        for (const QVariant &cv : clips) {
            const QVariantMap m = cv.toMap();
            if (m.value("clipId").toString() != cid) continue;
            QVariantMap applied = m_appliedClips.value(cid);
            applied["wipeParams"] = wipeParamsFor(m);
            m_appliedClips.insert(cid, applied);
            break;
        }
    }
    m_lastAppliedClips = clips;
    if (m_hasPendingClips) {
        m_hasPendingClips = false;
        m_pendingClips.clear();
        m_pendingClipsTimer->stop();
    }
    for (const QVariant &cv : clips) {
        const QVariantMap m = cv.toMap();
        const QString cid = m.value("clipId").toString();
        QString path = m.value("itemPath").toString();
        if (path.startsWith("file://")) path = path.mid(7);
        if (!cid.isEmpty() && !path.isEmpty() && m_assetFailures.contains(path)) emit clipMediaMissing(cid);
    }
    ++m_liveTransitionUpdates;
    qDebug() << "setClips: live transition update -" << cids.size() << "transition(s), no teardown";
    // A paused pipeline shows the new value only after a flushing seek to
    // the same position (same as the live effect params).
    if (!m_playing && m_totalDuration > 0) seekImpl(m_position, false, false);
    emit timelineReady();
    return true;
}

bool TimelineEngine::tryApplyLiveEffectChanges(const QVariantList &clips)
{
    if (!m_pipeline || !m_timeline || !m_hasAppliedClips) return false;
    if (!(canvasFor(clips) == m_builtCanvas)) return false;
    if (clips.size() != m_lastAppliedClips.size()) return false;

    struct Item { QString cid; GESClip *clip; QVector<ClipEffects::LiveOp> ops; QString newEffects; };
    QVector<Item> items;
    for (int i = 0; i < clips.size(); ++i) {
        QVariantMap a = m_lastAppliedClips[i].toMap();
        QVariantMap b = clips[i].toMap();
        const QVariant ea = a.take("effects");
        const QVariant eb = b.take("effects");
        if (a != b) return false;
        if (ea == eb) continue;
        const QString cid = b.value("clipId").toString();
        if (cid.isEmpty()) return false;
        GESClip *clip = m_clipObjects.value(cid, nullptr);
        if (!clip) return false;
        if (!m_appliedClips.contains(cid)) return false;
        if (m_appliedClips.value(cid).value("effects").toString() != ea.toString()) return false;
        QVector<ClipEffects::LiveOp> ops;
        if (!ClipEffects::planLiveUpdate(ea.toString(), eb.toString(), ops)) return false;
        if (!ClipEffects::canApplyLive(clip, ops)) return false;
        items.append({cid, clip, ops, eb.toString()});
    }
    if (items.isEmpty()) return false;

    bool needsCommit = false, needsRefresh = false, ok = true;
    int nOps = 0;
    for (const Item &it : items) {
        nOps += it.ops.size();
        if (!ClipEffects::applyLive(it.clip, it.ops, m_projectDir, needsCommit, needsRefresh)) ok = false;
    }
    if (!ok) {
        qWarning() << "setClips: live effect update failed - full rebuild";
        return false;
    }

    for (const Item &it : items) {
        QVariantMap applied = m_appliedClips.value(it.cid);
        applied["effects"] = it.newEffects;
        m_appliedClips.insert(it.cid, applied);
    }
    m_lastAppliedClips = clips;
    if (m_hasPendingClips) {
        // Latest list wins: the parked list is older than this one.
        m_hasPendingClips = false;
        m_pendingClips.clear();
        m_pendingClipsTimer->stop();
    }
    // QML cleared every "media missing" marker before calling setClips();
    // only addClipToGES() re-emits them, so re-emit here.
    for (const QVariant &cv : clips) {
        const QVariantMap m = cv.toMap();
        const QString cid = m.value("clipId").toString();
        QString path = m.value("itemPath").toString();
        if (path.startsWith("file://")) path = path.mid(7);
        if (!cid.isEmpty() && !path.isEmpty() && m_assetFailures.contains(path)) emit clipMediaMissing(cid);
    }
    ++m_liveEffectUpdates;
    qDebug() << "setClips: live effect update -" << items.size() << "clip(s)," << nOps << "ops, no teardown";
    if (needsCommit) {
        // Serialized through the commit guard: commits right away, or
        // coalesces into one follow-up commit; while paused the frame is
        // refreshed once after the last commit lands.
        commitTrackActivation();
    } else if (needsRefresh && !m_playing && m_totalDuration > 0) {
        // A param / keyframe changed on the live element: a PAUSED pipeline
        // shows the new value only after a flushing seek to the same
        // position (what the inspector slider and the keyframe editor
        // already did after their own edits). seek() queues itself behind
        // an in-flight commit/async operation.
        seekImpl(m_position, false, false);
    }
    emit timelineReady();
    return true;
}

QVariantMap TimelineEngine::clipPlacement(const QString &clipId) const
{
    QVariantMap out{{"ok", false}};
    if (clipId == QLatin1String(ClipEffects::kTimelineGradeId)) {     // the finished picture is the canvas
        const int w = canvasWidth(), h = canvasHeight();
        return {{"ok", w > 0 && h > 0}, {"x", 0.0}, {"y", 0.0}, {"width", double(w)}, {"height", double(h)},
                {"canvasWidth", w}, {"canvasHeight", h}};
    }
    GESClip *clip = m_clipObjects.value(clipId, nullptr);
    if (!clip) return out;
    // The positioner's float properties are the authoritative placement
    // (the int posx/posy/width/height follow them).
    gfloat fx = 0, fy = 0, fw = 0, fh = 0;
    ges_timeline_element_get_child_properties(GES_TIMELINE_ELEMENT(clip), "fposx", &fx, "fposy", &fy,
                                              "fwidth", &fw, "fheight", &fh, NULL);
    out["ok"] = fw > 0 && fh > 0;
    out["x"] = double(fx); out["y"] = double(fy);
    out["width"] = double(fw); out["height"] = double(fh);
    out["canvasWidth"] = canvasWidth(); out["canvasHeight"] = canvasHeight();
    return out;
}

QVariantMap TimelineEngine::clipEffectParamDebug(const QString &clipId, const QString &effectId,
                                                 const QString &param, const QVariantList &timelineSec) const
{
    GESClip *clip = m_clipObjects.value(clipId, nullptr);
    return ClipEffects::paramDebug(clip, effectId, param, timelineSec);
}

QVariantList TimelineEngine::clipEffectsDebug(const QString &clipId) const
{
    GESClip *clip = m_clipObjects.value(clipId, nullptr);
    return ClipEffects::effectsDebug(clip);
}

void TimelineEngine::commitTrackActivation()
{
    if (!m_timeline) return;

    // Optional (m_liveRefreshSeek, off by default): refresh seek while
    // PAUSED, once, after the LAST commit lands (onCommitCompleted()). The
    // commit's own NLE stack update already re-prerolls the new frame.
    if (m_liveRefreshSeek && !m_playing && m_totalDuration > 0) m_refreshSeekAfterCommit = true;

    // A commit is already in flight (or the pipeline is mid-async): one
    // follow-up commit applies every pending change; onCommitCompleted /
    // ASYNC_DONE / asyncTimeoutCallback() issue it.
    if (m_commitInFlight || isBusyAsync()) {
        if (!m_commitWanted) ++m_commitsCoalesced;
        m_commitWanted = true;
        qDebug() << "commitTrackActivation: commit in flight/async busy - coalesced into follow-up";
        return;
    }
    issueCommit(CommitKind::Live, "track activation / live edit");
}

void TimelineEngine::setTrackVideoHidden(const QString &trackId, bool hidden)
{
    if (hidden == m_hiddenVideoTracks.contains(trackId)) return;
    if (hidden) m_hiddenVideoTracks.insert(trackId);
    else        m_hiddenVideoTracks.remove(trackId);
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it)
        if (TrackBetween::sourceTrack(it.key()) == trackId) applyTrackActivation(it.key());
    commitTrackActivation();
}

// The mute property changes audio at the SOURCE, but up to ~1 s of already
// rendered audio sits in the pipeline's queues and would still be heard (or,
// when paused, played on resume). A flushing seek to the current position
// (what the old layer-deactivation commit did implicitly) drops it.
void TimelineEngine::flushAfterAudioMuteChange()
{
    if (!m_pipeline || m_totalDuration <= 0) return;
    // The seek queued here runs after the in-flight commit lands.
    if (m_commitInFlight) {
        if (m_nextSeek < 0) { m_nextSeek = m_position; m_nextSeekFast = false; m_nextSeekScrub = false; }
        return;
    }
    if (m_commitPending || isBusyAsync()) return;
    seekImpl(m_position, false, false);
}

void TimelineEngine::setTrackAudioMuted(const QString &trackId, bool muted)
{
    if (muted == m_mutedAudioTracks.contains(trackId)) return;
    if (muted) m_mutedAudioTracks.insert(trackId);
    else       m_mutedAudioTracks.remove(trackId);
    // Live element property on the audio sources: no timeline commit needed.
    // applyTrackActivation() re-activates a layer that an older build /
    // earlier state had deactivated (and commits only in that case).
    const bool wasInactive = layerAudioInactive(trackId);
    if (wasInactive) {
        applyTrackActivation(trackId);
        commitTrackActivation();
    }
    applyTrackVolume(trackId);
    if (!wasInactive) flushAfterAudioMuteChange();
}

void TimelineEngine::setTrackStates(const QVariantList &tracks)
{
    QSet<QString> hidden, muted;
    QHash<QString, double> volumes, pans;
    for (const QVariant &v : tracks) {
        const QVariantMap m = v.toMap();
        const QString id = m.value("trackId").toString();
        if (id.isEmpty()) continue;
        if (m.value("hidden").toBool()) hidden.insert(id);
        if (m.value("muted").toBool())  muted.insert(id);
        volumes.insert(id, m.contains("volume") ? m.value("volume").toDouble() : 1.0);
        pans.insert(id, m.contains("pan") ? m.value("pan").toDouble() : 0.0);
    }

    const bool hiddenChanged = !(hidden == m_hiddenVideoTracks);
    const bool muteChanged   = !(muted == m_mutedAudioTracks);
    if (hiddenChanged || muteChanged) {
        m_hiddenVideoTracks = hidden;
        m_mutedAudioTracks  = muted;
        qDebug() << "setTrackStates: hidden video tracks:" << hidden
                 << "muted audio tracks:" << muted;
    }
    // Audio mute is a live source volume (applyTrackVolume below) and
    // needs no commit. Layer activation only changes for hidden VIDEO
    // rows - or when an audio layer is still deactivated and must be
    // re-activated (audio rows are always active now).
    bool audioLayerToReactivate = false;
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it)
        if (layerAudioInactive(it.key())) { audioLayerToReactivate = true; break; }
    if (hiddenChanged || audioLayerToReactivate) {
        reapplyAllTrackActivations();
        commitTrackActivation();
    }

    // Volume/pan are applied regardless of whether hide/mute changed (a
    // load with unchanged activation flags still has to restore them).
    m_trackVolumes = volumes;
    reapplyAllTrackVolumes();
    m_trackPans = pans;
    reapplyAllTrackPans();

    if (muteChanged && !hiddenChanged && !audioLayerToReactivate)
        flushAfterAudioMuteChange();
}

QVariantMap TimelineEngine::trackActivationDebug() const
{
    QVariantMap out;
    GESTrack *vt = gesTrackOfType(GES_TRACK_TYPE_VIDEO);
    GESTrack *at = gesTrackOfType(GES_TRACK_TYPE_AUDIO);
    for (auto it = m_layers.constBegin(); it != m_layers.constEnd(); ++it) {
        QVariantMap one;
        one["priority"] = (int)ges_layer_get_priority(it.value());
        if (vt) one["videoActive"] = (bool)ges_layer_get_active_for_track(it.value(), vt);
        if (at) {
            const bool layerFlag = (bool)ges_layer_get_active_for_track(it.value(), at);
            one["audioLayerActive"] = layerFlag;   // real GES layer flag
            // "audible": audio rows are muted at the source, not deactivated
            one["audioActive"] = it.key().startsWith(QLatin1Char('A'))
                                     ? (layerFlag && !m_mutedAudioTracks.contains(it.key()))
                                     : layerFlag;
        }
        out[it.key()] = one;
    }
    return out;
}

void TimelineEngine::ensureLayers(const QStringList &trackIds)
{
    if (!m_timeline) return;

    // Video: csökkenő szám = alacsonyabb priority (felül van), pl. V3(pri=0),
    // V2(pri=1), V1(pri=2). Audio: növekvő szám = növekvő priority (video alatt).
    const QStringList orderedIds = ClipBuilder::orderedTrackIds(trackIds);

    // Felesleges layerek törlése (amelyek nincsenek az orderedIds-ben)
    QStringList toRemove;
    for (auto it = m_layers.begin(); it != m_layers.end(); ++it) {
        if (!orderedIds.contains(it.key())) {
            toRemove.append(it.key());
        }
    }
    for (const QString &id : toRemove) {
        GESLayer *layer = m_layers.take(id);
        // Klipek törlése a layerről mielőtt eltávolítjuk
        GList *layerClips = ges_layer_get_clips(layer);
        for (GList *l = layerClips; l != NULL; l = l->next) {
            removeClipFromLayer(layer, GES_CLIP(l->data));
        }
        g_list_free_full(layerClips, gst_object_unref);
        ges_timeline_remove_layer(m_timeline, layer);
        qDebug() << "ensureLayers: Removed layer" << id;
    }

    // Hiányzó layerek létrehozása
    for (const QString &id : orderedIds) {
        if (!m_layers.contains(id)) {
            GESLayer *layer = ges_timeline_append_layer(m_timeline);
            m_layers[id] = layer;
            qDebug() << "ensureLayers: Created layer" << id;
        }
    }

    // Prioritások újraszámolása az aktuális sorrend alapján
    for (int i = 0; i < orderedIds.size(); i++) {
        GESLayer *layer = m_layers.value(orderedIds[i]);
        if (layer) {
            ges_layer_set_priority(layer, i);
        }
    }

    // A layer created just now starts out active for every track, so the
    // remembered hide/mute state has to be pushed back onto it. No commit
    // here on purpose: ensureLayers() is only ever called from
    // createPipeline() (no timeline attached yet) and from setClips()
    // (which commits a few lines later anyway).
    reapplyAllTrackActivations();
    reapplyAllTrackVolumes();
    reapplyAllTrackPans();

    qDebug() << "ensureLayers: Active layers:" << orderedIds << "total:" << m_layers.size();
}
