#ifndef TIMELINEENGINE_H
#define TIMELINEENGINE_H

#include <QObject>
#include <QImage>
#include <QQuickItem>
#include <QQuickImageProvider>
#include <QQuickWindow>
#include <QPointer>
#include <QString>
#include <QList>
#include <QVector>
#include <QTimer>
#include <QMap>
#include <QHash>
#include <QSet>
#include <QVariant>
#include <gst/gst.h>
#include <memory>
#include <atomic>
#include <QElapsedTimer>
#include <QMutex>
#include "GlWorkload.h"
#include "ScrubAudio.h"
#include "TimelineClip.h"
#include <gst/video/videooverlay.h>

// Qt "signals" kulcsszó ütközik a GLib-bel
#ifdef signals
#undef signals
#endif
#include <ges/ges.h>
#define signals Q_SIGNALS

class AssetLoader;

// Project canvas the video track's caps are built from: even-rounded size
// plus the frame-rate fraction. Compared by setClips() to decide whether the
// no-op / incremental fast paths are still valid.
struct CanvasSpec {
    int width = 1920, height = 1080, fpsN = 30, fpsD = 1;
    bool operator==(const CanvasSpec &o) const {
        return width == o.width && height == o.height && fpsN == o.fpsN && fpsD == o.fpsD;
    }
};

namespace NestedSource { struct PreviewState; }

class TimelineEngine : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool playing READ isPlaying NOTIFY playingChanged)
    Q_PROPERTY(qint64 position READ position NOTIFY positionChanged)
    Q_PROPERTY(qint64 totalDuration READ totalDuration NOTIFY totalDurationChanged)
    Q_PROPERTY(bool inGap READ inGap NOTIFY inGapChanged)
    // True for the duration of a full GES teardown+rebuild (setClips()'s
    // slow path - the only one reloadAssets() ever takes, since an asset
    // swap always disqualifies the incremental fast path). Lets QML show
    // a "switching..." indicator and block play/seek while it's true,
    // instead of letting the user interact with - or just glance at - the
    // torn-down/partially-rebuilt timeline mid-reload.
    Q_PROPERTY(bool reloadingAssets READ isReloadingAssets NOTIFY reloadingAssetsChanged)
    // qml6glsink spike (feature/qml6-gl-video-sink branch): lets
    // ProjectMonitor.qml pick between the native-window VideoOutput item
    // and the GstGLQt6VideoItem declaratively, instead of QML reading
    // GCS_VIDEO_SINK itself.
    Q_PROPERTY(bool glVideoSink READ isGLVideoSink CONSTANT)
    // Held picture during a full rebuild (holdFrame()): while frameHeld,
    // ProjectMonitor shows image://heldframe/<heldFrameKey> exactly over the
    // video item, so the rebuild's cleared sink (READY quiesce) and its
    // re-preroll frame are never seen.
    Q_PROPERTY(bool frameHeld READ frameHeld NOTIFY frameHeldChanged)
    Q_PROPERTY(QString heldFrameKey READ heldFrameKey NOTIFY frameHeldChanged)
    // Project canvas size of the currently built timeline (0 until built);
    // the Project Monitor uses it to outline the canvas.
    Q_PROPERTY(int canvasWidth READ canvasWidth NOTIFY canvasSizeChanged)
    Q_PROPERTY(int canvasHeight READ canvasHeight NOTIFY canvasSizeChanged)
    // GL timeline mode of the preview (GlTimeline.h); a render submitted
    // from the UI uses the same mode (RenderSettings.qml -> "glTimeline").
    Q_PROPERTY(bool glMode READ glMode NOTIFY glModeChanged)
    // True while the media loader thread has been stuck on one source file for
    // longer than kMediaStallMs (a hung disk/network share); stalledMediaPath
    // is that file. Resolve with skipStalledMedia() or abortMediaLoad().
    Q_PROPERTY(bool mediaLoadStalled READ mediaLoadStalled NOTIFY mediaLoadStalledChanged)
    Q_PROPERTY(QString stalledMediaPath READ stalledMediaPath NOTIFY mediaLoadStalledChanged)
    // Mount point stalledMediaPath lives on (what skipStalledMedia(true) applies to).
    Q_PROPERTY(QString stalledMediaMountRoot READ stalledMediaMountRoot NOTIFY mediaLoadStalledChanged)
    // With mediaLoadStalled: the loader is not stuck on a file of its own but
    // waits behind an already-skipped (abandoned) load that still holds GES's
    // cache lock; skipStalledMedia() has nothing to act on in that state.
    Q_PROPERTY(bool mediaLoadBlockedByAbandoned READ mediaLoadBlockedByAbandoned NOTIFY mediaLoadStalledChanged)

public:
    explicit TimelineEngine(QObject *parent = nullptr);
    ~TimelineEngine();

    Q_INVOKABLE void setClips(const QVariantList &clips);
    // Forces the NEXT setClips() call to fully re-resolve every GES asset
    // from scratch, instead of reusing m_assetCache or taking the no-op/
    // incremental fast paths - the only way an installed GES proxy
    // (ges_asset_set_proxy(), see ProxyAssets.h) can actually reach
    // preview. m_assetCache holds the pre-proxy GESAsset* per path and
    // would otherwise short-circuit the request entirely (the redirect
    // lives in GES's asset-cache lookup/request path, which this skip
    // never re-enters); separately, setClips()'s own byte-identical no-op
    // check and its three incremental add/remove/trim fast paths would
    // all conclude "nothing changed" against the same clip list, since
    // installing a proxy changes nothing about startTime/duration/
    // itemPath/trackId - the fields those paths diff on.
    //
    // Replays m_lastAppliedClips (the last setClips() INPUT, which is
    // exactly the shape setClips() itself expects) through the existing
    // commit-pending gate inside setClips() - no separate guard needed
    // here, that gate already defers safely if a previous commit is
    // still in flight (see setClips()'s own extensive comment on why -
    // this is the exact crash class a live reload must not reintroduce).
    // A one-shot invalidation: does NOT permanently disable the fast
    // paths, only forces the next call past them.
    Q_INVOKABLE void reloadAssets();
    // Only the cache-invalidation half of reloadAssets(): drops m_assetCache
    // and m_assetFailures, no rebuild/replay. For a caller that is about to
    // run a full setClips() anyway and just needs it to resolve every asset
    // fresh (so it sees the current proxy installs).
    Q_INVOKABLE void invalidateAssetCache();
    // Clears the remembered missing/unreadable-media results and runs `clips`
    // (the caller's current clip list: relinked paths have not been through
    // setClips() yet) through the normal path, forcing a full rebuild, so
    // media that has become available again is picked up.
    Q_INVOKABLE void retryUnavailableMedia(const QVariantList &clips);
    // Give up on the file the loader is stuck on (see mediaLoadStalled): it is
    // treated as unreadable. wholeDrive also marks every queued file on the
    // same mount point. Loading continues on a fresh loader thread.
    Q_INVOKABLE void skipStalledMedia(bool wholeDrive);
    // "" or what this GStreamer lacks for a clip with another speed.
    Q_INVOKABLE QString speedMissing(bool sound) const;
    // Drop the pending clip list and the queued loads and emit timelineReady()
    // so a waiting loading dialog closes. The in-flight load cannot be cancelled.
    Q_INVOKABLE void abortMediaLoad();
    bool mediaLoadStalled() const { return m_mediaLoadStalled; }
    // A canvas of its own instead of the project's (the Clip Monitor shows a
    // timeline that is not the open one). Before setClips().
    Q_INVOKABLE void setCanvas(int width, int height, const QString &fps);
    int canvasWidth() const { return m_builtCanvas.width; }
    int canvasHeight() const { return m_builtCanvas.height; }
    QString stalledMediaPath() const { return m_stalledMediaPath; }
    QString stalledMediaMountRoot() const { return m_stalledMediaMountRoot; }
    bool mediaLoadBlockedByAbandoned() const { return m_mediaLoadBlocked; }
    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    // fast=true uses a KEY_UNIT seek (snaps to the nearest keyframe
    // instead of decoding forward to the exact frame) - much cheaper per
    // seek, meant for live scrubbing where a steady stream of seeks is
    // in flight; fast=false (default) is the normal frame-accurate seek
    // used everywhere else (programmatic nav, release-to-commit).
    Q_INVOKABLE void seek(qint64 positionMs, bool fast = false);
    // A single frame step while paused (frame_back / frame_fwd, key repeat,
    // jog knob): exactly seek(positionMs) - same flags, same busy/queued
    // handling - plus arming the audio scrub tap (ScrubAudio) for that very
    // seek, so a short grain of the audio at the new position is heard. Does
    // nothing extra while playing or when the "audio/scrubOnStep" app setting
    // is off. Every other caller keeps using seek().
    Q_INVOKABLE void stepSeek(qint64 positionMs);
    Q_INVOKABLE void setWindowId(qulonglong windowId);
    // setWindowId() deliberately ignores windowId==0 (a transient QML
    // binding value during startup must never erase a good handle) - this
    // is the explicit counterpart for when the native video window was
    // actually destroyed (VideoOutput::releaseResources()), so the engine
    // doesn't keep handing a dead window handle to the GStreamer overlay.
    Q_INVOKABLE void clearWindowId();
    // qml6glsink spike counterpart to setWindowId()/clearWindowId():
    // item must have Qt6GLVideoItem::itemInitialized === true (its GL
    // context must already exist) or ges_pipeline_preview_set_video_sink()
    // will fail the sink's NULL->READY transition - QML is responsible for
    // only calling this once that's true (see ProjectMonitor.qml's
    // onItemInitializedChanged gate, not Component.onCompleted).
    Q_INVOKABLE void setGLVideoItem(QQuickItem *item);
    Q_INVOKABLE void clearGLVideoItem();
    Q_INVOKABLE void refreshVideo();
    Q_INVOKABLE void setDecoderPreference(const QString &decoder);
    // denominator: 1 = full res, 2 = half, 4 = quarter. Scales the LIVE
    // preview's actual decode/render resolution down via a videoscale +
    // capsfilter inserted into the GESPipeline's (playbin-based)
    // "video-filter" slot - a real performance knob, not just a smaller
    // display widget. Export/render resolution is untouched - that's a
    // separate pipeline (RenderEngine) built fresh per render.
    Q_INVOKABLE void setPreviewScale(int denominator);
    // Saves the CURRENTLY DISPLAYED frame (whatever position the
    // pipeline is paused/seeked to) as a PNG at outputPath, at the
    // project's own resolution - for the Color Key effect's "pick a
    // color from the video" eyedropper (the native video overlay window
    // isn't part of the Qt scene graph, so QQuickWindow::grabWindow()
    // can't see it - this is GES's own purpose-built thumbnail API
    // instead, ges_pipeline_save_thumbnail(), no manual pad-probe/buffer
    // mapping needed). Returns "" on failure.
    Q_INVOKABLE QString captureCurrentFrame(const QString &outputPath);
    // Test seam (tests/render_equiv): writes the frame the preview sink
    // currently holds (qml6glsink last-sample: the RGBA canvas exactly as
    // displayed, before any Qt scaling) as raw RGBA to outputPath plus
    // outputPath + ".json" {width,height,stride,pts,caps}. The caller seeks
    // first (seek(), accurate) and waits for the paused frame. Returns the
    // JSON text, "" on failure. Only with GCS_TEST_API set.
    Q_INVOKABLE QString grabCanvasFrame(const QString &outputPath);
    // Read-only copy of the frame the preview sink holds (qml6glsink
    // last-sample, RGBA canvas as displayed) - the body of grabCanvasFrame()
    // without the test gate. Mapping the sample is the GL download (the one
    // readback CPU mode allows). On failure *err is one of no_preview_sink,
    // native_sink, not_prerolled, bad_format, map_failed. capsOut / mapUs
    // are optional (caps string, map+copy time in microseconds). Never
    // seeks, never touches the pipeline state; GUI thread only.
    bool copyLastCanvasFrame(QImage *rgba, qint64 *ptsNs, QString *err, QString *capsOut = nullptr,
                             qint64 *mapUs = nullptr) const;
    // "" when the preview sink can deliver frames, else why not:
    // native_sink (GCS_VIDEO_SINK=native) | no_preview_sink (no GL sink installed now,
    // e.g. another workspace is shown).
    QString previewSinkProblem() const;
    // PTS (ns) of the sink's last sample without mapping it; -1 = none.
    Q_INVOKABLE qint64 lastCanvasPtsNs() const;
    // Test seam (tests/render_equiv/test_app_effects_noflash.py), only with
    // GCS_TEST_API set: a buffer probe on the preview sink's input records
    // every frame the monitor is handed - {ms (since the watch started),
    // pts, max (largest RGB value on an 8 px sample grid), lit (fraction of
    // samples above 24), bbox [x0,y0,x1,y1] of those samples or null} - and
    // a {ms, cleared: true} entry when the sink drops its picture (PAUSED ->
    // READY, qml6glsink setBuffer(NULL)). setFrameWatch(true) clears the
    // log; frameWatchLog() returns it so far.
    Q_INVOKABLE bool setFrameWatch(bool on);
    bool frameHeld() const { return m_frameHeld; }
    QString heldFrameKey() const;
    // The image provider behind image://heldframe/ (process-wide store,
    // keyed per engine; registered in main.cpp).
    static QQuickImageProvider *createHeldFrameProvider();
    Q_INVOKABLE QVariantList frameWatchLog();
    // No commit / rebuild / seek / asset reload in flight and no clip list
    // waiting for its media: the preview shows
    // the settled state of the timeline.
    Q_INVOKABLE bool previewSettled() const;
    // Incremented by every seek()/stepSeek() call (not by the queued
    // replays of a seek inside the engine): "did anyone seek meanwhile".
    Q_INVOKABLE quint64 seekSerial() const { return m_seekSerial; }
    // Set by the preview_frame probe while it moves the playhead on its own:
    // QML views must not follow that (TimelinePanel auto-scroll).
    Q_PROPERTY(bool transientSeek READ transientSeek WRITE setTransientSeek NOTIFY transientSeekChanged)
    bool transientSeek() const { return m_transientSeek; }
    void setTransientSeek(bool on);
    bool glMode() const { return m_glMode; }
    // Project directory, used to resolve relative LUT/overlay asset paths
    // stored in a clip's effects JSON (ClipEffects::resolveAssetPath()).
    // Must be set before any clip carrying such a path is applied.
    Q_INVOKABLE void setProjectDir(const QString &dir) { m_projectDir = dir; refreshTimelineGradePaths(); }
    // Live parameter update for an already-applied effect on an
    // already-live GESClip - e.g. an inspector slider being dragged.
    // Resolves the clip via m_clipObjects (borrowed pointer, see its
    // declaration comment) and calls ClipEffects::setParam() directly.
    // Deliberately NOT gated on m_commitPending/isBusyAsync(): this only
    // sets a property on an object that already exists and is already
    // live in the timeline, it never tears anything down or rebuilds the
    // GES graph - unlike setClips(), which is why THAT path needs the
    // gate. Flagged for live empirical verification per project policy
    // before being trusted under heavy scrubbing load.
    Q_INVOKABLE bool setClipEffectParam(const QString &clipId, const QString &effectId,
                                         const QString &param, const QVariant &value);

    // Live grade update during a Colour-tab drag: the clip's whole grade
    // entry (JSON object, as stored in its effects) goes to the built grade
    // element's "graph" param in place - no model write, no rebuild, no undo
    // step (the release writes the grade through TimelinePanel.setClipGrade).
    // False when the clip has no live grade element (e.g. the drag started on
    // a clip without a grade yet - then the commit rebuilds).
    Q_INVOKABLE bool setClipGradeLive(const QString &clipId, const QString &gradeJson);
    // Node thumbnails of ONE clip's grade (the Colour tab's selected clip,
    // while the tab is visible): switches the grade element's "node-thumbs"
    // on (any other clip's off) or off (clipId "" or on=false). Live, kept
    // across rebuilds of that clip. Atlases arrive as gradeNodeThumbsChanged()
    // and are served as image://nodethumb/<clipId>/<nodeId>/<rev>
    // (NodeThumbs.h). Returns whether the clip's grade element was found
    // (the flag is remembered either way).
    // The grade of the whole timeline ("" = none): behind the finished picture
    // of the monitor (RenderEngine puts the same element into the export).
    Q_INVOKABLE void setTimelineGrade(const QString &gradeJson);
    Q_INVOKABLE bool setGradeNodeThumbs(const QString &clipId, bool on, int width = 128);
    Q_INVOKABLE QString gradeNodeThumbsClip() const { return m_nodeThumbClip; }
    // Stop / resume producing atlases for the current clip without dropping the
    // last one (shown meanwhile). Resuming refreshes a paused frame once.
    Q_INVOKABLE void pauseGradeNodeThumbs(bool paused);
    // Test seam: NodeThumbs::info() of the clip's newest atlas.
    Q_INVOKABLE QVariantMap gradeNodeThumbsInfo(const QString &clipId) const;
    // The INPUT picture of one grade node of one clip (the Colour tab's
    // qualifier picker and Highlight work on it, as Resolve's): switches the
    // clip's grade element "probe-node" on (any other clip's off; clipId ""
    // = off). Pictures arrive as gradeProbeChanged(); copyGradeProbe() hands
    // out the newest. Kept across rebuilds of that clip.
    Q_INVOKABLE bool setGradeProbe(const QString &clipId, const QString &nodeId, int width = 960);
    bool copyGradeProbe(QImage *rgba, QString *nodeId, int *rev) const;
    // The node's key (matte, white = selected) of the same frame; null when
    // the node makes none (disabled, a mixer).
    QImage gradeProbeKey() const { return m_probeImageNode == m_probeNode ? m_probeKeyImage : QImage(); }
    // Test seam: {clip, node, width, height, rev} of the newest probe picture.
    Q_INVOKABLE QVariantMap gradeProbeInfo() const;
    // Where the clip's picture lands on the canvas right now, as the live
    // frame positioner has it (Position and Zoom, keyframes at the last
    // shown frame): {ok, x, y, width, height} in canvas pixels, plus the
    // canvas size {canvasWidth, canvasHeight}. Colour tab: the Highlight /
    // picker / window overlays follow the clip's placement on the monitor.
    Q_INVOKABLE QVariantMap clipPlacement(const QString &clipId) const;

    // Same contract as setClipEffectParam() above, for a TITLE clip's
    // GES child properties (text / font-desc / colours / xpos / ypos /
    // ...). Used by the title inspector panel for responsive editing.
    //
    // VERIFIED LIVE (standalone GES probe, GES 1.24.2): the property
    // write itself takes effect immediately on a live GESTitleSource,
    // but on a PAUSED pipeline nothing reaches the screen until a
    // FLUSHING seek - so the QML caller must re-seek to the current
    // position afterwards, exactly like EffectParamSlider.qml does.
    Q_INVOKABLE bool setTitleParam(const QString &clipId, const QString &param,
                                    const QVariant &value);

    // --- Per-track hide (video) / mute (audio) ------------------------
    //
    // Architecture this relies on (verified empirically, see
    // applyTrackActivation()): the pipeline has exactly TWO GESTracks -
    // one video, one audio, created by ges_timeline_new_audio_video().
    // Each UI track row (V1, V2, A1, A2, ...) is a separate GESLayer
    // inside that same pair of tracks. A "linked" A/V pair is two
    // SEPARATE clip rows on two separate layers (a video-only row on
    // V1 and an audio-only row on A1 - see TimelinePanel.qml's comment
    // about findLinkedAudioRow()), so hiding V1 and muting A1 are
    // inherently independent operations: they touch different layers.
    //
    // The mechanism is ges_layer_set_active_for_tracks(), restricted to
    // the ONE GESTrack whose media type this UI track represents - so
    // even a layer that happens to hold a combined A/V clip only loses
    // the side being toggled. Verified live on GES 1.24.2 with a
    // standalone harness: toggling during PLAYING makes the composited
    // video go black (I420 mean 131.98 -> 53.34, i.e. exactly Y=16/UV=128)
    // while the audio peak keeps moving, and muting drives the audio peak
    // to exactly 0.0000 while the video keeps updating. The same harness
    // also confirmed the change does NOT take effect without a following
    // ges_timeline_commit() - hence commitTrackActivation().
    Q_INVOKABLE void setTrackVideoHidden(const QString &trackId, bool hidden);
    Q_INVOKABLE void setTrackAudioMuted(const QString &trackId, bool muted);
    Q_INVOKABLE bool isTrackVideoHidden(const QString &trackId) const
        { return m_hiddenVideoTracks.contains(trackId); }
    Q_INVOKABLE bool isTrackAudioMuted(const QString &trackId) const
        { return m_mutedAudioTracks.contains(trackId); }
    // Track-level gain. Linear (1.0 = unchanged), applied to the "volume"
    // child property of every audio source in the track's layer.
    Q_INVOKABLE void setTrackVolume(const QString &trackId, double volume);
    Q_INVOKABLE double trackVolume(const QString &trackId) const
        { return m_trackVolumes.value(trackId, 1.0); }
    // Test/automation helper: the "volume" child property actually set on the
    // audio sources of this track's layer, read back from GES (one entry per clip).
    Q_INVOKABLE QVariantList trackVolumeDebug(const QString &trackId) const;
    // Same, for audio track mute (true = the sources carry the muted volume).
    Q_INVOKABLE QVariantList trackMuteDebug(const QString &trackId) const;

    // Track pan (-1.0 left ... 0 center ... +1.0 right). Applied to the
    // hidden audiopanorama effect (stage C3) on every clip of the layer.
    Q_INVOKABLE void setTrackPan(const QString &trackId, double pan);
    Q_INVOKABLE double trackPan(const QString &trackId) const
        { return m_trackPans.value(trackId, 0.0); }
    // Test/automation helper: the "panorama" child property of the pan
    // effects in this track's layer, one entry per clip.
    Q_INVOKABLE QVariantList trackPanDebug(const QString &trackId) const;
    // Test/automation helper: per top effect of a clip {id, active, nleActive}
    // (GES "active" flag and the NLE operation's own "active").
    Q_INVOKABLE QVariantList clipEffectsDebug(const QString &clipId) const;
    // One top-effect parameter as the live pipeline sees it (tests): the
    // child property value, whether a keyframe binding drives it, the
    // binding's value at the given TIMELINE times (seconds) and its control
    // points. ClipEffects::paramDebug().
    Q_INVOKABLE QVariantMap clipEffectParamDebug(const QString &clipId, const QString &effectId,
                                                 const QString &param, const QVariantList &timelineSec) const;
    // A user/API seek has not landed yet (ASYNC_DONE pending). Read-only.
    Q_INVOKABLE bool isSeeking() const { return m_isSeeking; }

    // Master gain (linear). Applied by the preview-only "audio-filter" bin
    // (volume + level) installed in createPipeline(); the render folds it
    // into each clip's trackVolume instead.
    Q_INVOKABLE void setMasterVolume(double volume);
    Q_INVOKABLE double masterVolume() const { return m_masterVolume; }
    // Bulk form for project load / track-list rebuild: each entry is a
    // map with "trackId", "hidden" and "muted". Replaces the engine's
    // whole notion of which tracks are hidden/muted in one commit, so a
    // newly loaded project can't inherit the previous one's state.
    Q_INVOKABLE void setTrackStates(const QVariantList &tracks);
    // Reads the activation flags back out of GES itself (not out of this
    // class's own bookkeeping), per layer, for both the video and the
    // audio GESTrack. Exists so a test/automation run can assert what
    // the GES graph ACTUALLY has, rather than what we think we set.
    // Returns { "<trackId>": { "videoActive": bool, "audioActive": bool } }.
    Q_INVOKABLE QVariantMap trackActivationDebug() const;

    // Length (seconds) of the source media behind a timeline clip, from
    // the already-resolved GES asset (m_assetCache - never runs discovery
    // here). Used by the QML transition code to know how much unused
    // source material ("handle") a clip has past its out-point. Returns
    // +infinity for still images (no length limit) and -1 when the asset
    // is not resolved yet / unknown.
    Q_INVOKABLE double sourceDurationSeconds(const QString &path) const;
    // Test/automation read-back of what GES ACTUALLY holds, per layer:
    // [{ layer, kind: "clip"|"transition", start, inpoint, duration }]
    // (seconds), sorted by layer then start.
    Q_INVOKABLE QVariantList gesLayoutDebug() const;
    // Test/automation: commit-guard counters { issued, landed, timedOut,
    // coalesced, stray, seekFailures, inFlight, wanted }.
    Q_INVOKABLE QVariantMap commitStats() const;
    // Test/automation: GESSource keep-alive counters { held, retainedTotal,
    // releasedTotal, disposed, peak, stuckWarnings, enabled,
    // lastEndedCommitSerial }; with details also "entries":
    // [{ name, ageMs, commitSerial, idle, reason }].
    Q_INVOKABLE QVariantMap retainStats(bool details = false) const;

    // Finished pictures that wait in front of the monitor while playing:
    // the setting playback/pictureBufferMb (0 = 2 seconds of them), and how
    // many pictures that is (0 = by time). Used from the next play() on.
    Q_INVOKABLE static int pictureBufferMb();
    Q_INVOKABLE static int pictureBuffer(int width, int height, int mb);
    Q_INVOKABLE int pictureBufferInUseForTests() const;
    Q_INVOKABLE int glContextsForTests() const;
    Q_INVOKABLE double canvasFps() const { return m_builtCanvas.fpsD > 0 ? double(m_builtCanvas.fpsN) / m_builtCanvas.fpsD : 0; }
    // Tests: inner timelines alive, previews and renders together.
    Q_INVOKABLE QVariantMap nestedStats() const;

    bool isPlaying() const { return m_playing; }
    qint64 position() const { return m_position; }
    qint64 totalDuration() const { return m_totalDuration; }
    bool inGap() const { return false; }
    bool isGLVideoSink() const;
    void shareGlDisplay(GstContext *context);   // any thread; takes the reference (GlDisplay.h)
    bool isReloadingAssets() const { return m_reloadingAssets; }

    qulonglong windowId() const;

signals:
    void playingChanged();
    // Per-channel levels from a GStreamer "level" element (dB). trackId is
    // "master" for the preview master meter (stage C1) or a real track id
    // for the per-track meters (stage C2).
    void audioLevel(const QString &trackId, double peakL, double peakR,
                    double holdL, double holdR);
    void positionChanged();
    void transientSeekChanged();
    void canvasSizeChanged();
    void clipEffectParamSet();   // a live effect/grade parameter was set (scopes refresh)
    // A new node-thumbnail atlas of the clip's grade (see setGradeNodeThumbs()).
    void gradeNodeThumbsChanged(const QString &clipId, int rev);
    void gradeProbeChanged(int rev);
    void totalDurationChanged();
    void inGapChanged();
    void reloadingAssetsChanged();
    void mediaLoadStalledChanged();
    void error(const QString &message);
    // A source file failed to negotiate/link inside the pipeline (e.g. a
    // preview proxy GStreamer cannot decode in this chain). failingPath is
    // the file the failing demuxer was reading; the Backend matches it
    // against the installed proxies and reverts that one to its original.
    void proxyPlaybackFailed(const QString &failingPath);
    // A full rebuild never reached its first preroll within the watchdog
    // window: the Backend drops all installed proxies and rebuilds from the
    // originals (once - a second consecutive failure gives up, see
    // onPrerollWatchdog()).
    void proxyRebuildStuck();
    void timelineReady();  // Emitted when timeline commit is complete and pipeline is ready
    // A (re)build has reached the point where a picture is available again:
    // the first ASYNC_DONE (preroll) after the rebuild commit, or - when no
    // preroll will ever come (empty timeline, no layers, aborted media load,
    // watchdog give-up) - the moment that is known. timelineReady() /
    // reloadingAssetsChanged() fire BEFORE the preroll, so UI that must wait
    // for a playable preview (the proxy-switch overlay) uses this instead.
    void previewReady();
    void frameHeldChanged();
    // Emitted after a decoder-preference change rebuilt the pipeline from
    // scratch (destroyPipeline()+createPipeline() wipes the GES layers/
    // clips). The QML side owns the actual clip list, so it must respond
    // by calling updateTimelineEngine() again to repopulate the timeline.
    void glModeChanged();
    void decoderPreferenceApplied();
    // Emitted when setClips() had to shorten a clip because inPoint+duration
    // exceeded the source asset's real length - lets QML correct its own
    // clipsModel entry so the timeline draws what will actually play.
    void clipDurationClamped(const QString &clipId, double newDurationSeconds);
    // Emitted once per setClips() call for each clip whose source file
    // doesn't exist on disk right now (e.g. a Kdenlive-imported
    // placeholder for media that hasn't been relinked yet) - lets QML
    // mark that clip's box distinctly instead of silently leaving it
    // blank/unplayable with no visible explanation. QML must clear its
    // own markers before each setClips() call, since a clip that was
    // missing last time may have reappeared (and so gets no signal
    // this time).
    void clipMediaMissing(const QString &clipId);

private slots:
    void onPositionTimer();
    // timelinePtr: identity of the GESTimeline this commit notification
    // belongs to (the raw pointer, never dereferenced - compared only for
    // equality against the CURRENT m_timeline). Needed because
    // Qt::QueuedConnection means a commit notification from a pipeline
    // that setDecoderPreference() has since destroyed and replaced can
    // still be sitting in the event queue when it fires; acting on it
    // would seek/play the wrong (current) pipeline using stale state.
    // An earlier version of this guard used an incrementing generation
    // counter sampled on the GES streaming thread - that sample happened
    // too late (after the rebuild could already have bumped it) and
    // raced on an unsynchronized quint64 read/write across threads.
    // Pointer identity has neither problem: onTimelineCommited() reads
    // the timeline pointer it was handed by GES itself, not a separately
    // tracked counter.
    //
    // quint64, NOT quintptr: quintptr is not a registered Qt meta-type,
    // so QMetaObject::invokeMethod(..., Qt::QueuedConnection, Q_ARG(
    // quintptr, ...)) silently fails at runtime ("Unable to handle
    // unregistered datatype 'quintptr'") and this slot is simply never
    // invoked - which hung project loading entirely (the commit
    // notification that was supposed to finish it never arrived).
    // quint64 is large enough to hold any pointer on a 64-bit build and
    // is registered by Qt automatically.
    void onCommitCompleted(quint64 timelinePtr);

private:
    void createPipeline();
    void destroyPipeline();
    static gboolean busCallback(GstBus *bus, GstMessage *msg, gpointer data);
    static GstPadProbeReturn frameWatchProbe(GstPad *pad, GstPadProbeInfo *info, gpointer data);
    static void onTimelineCommited(GESTimeline *timeline, gpointer user_data);

    // Borrowed pointer to the single video / single audio GESTrack the
    // timeline owns. Never unreffed by the caller - the timeline owns it.
    GESTrack *gesTrackOfType(GESTrackType type) const;
    // True when this AUDIO row's layer is deactivated for the audio track.
    bool layerAudioInactive(const QString &trackId) const;
    void flushAfterAudioMuteChange();
    // Pushes m_hiddenVideoTracks / m_mutedAudioTracks onto the GES layer
    // graph. Does NOT commit - callers decide, because setClips() is
    // about to commit anyway.
    void applyTrackActivation(const QString &trackId);
    void reapplyAllTrackActivations();
    // Lightweight commit used for activation toggles and live effect edits.
    // Deliberately does NOT arm addAsyncTimeout(): an activation-only commit
    // does not reliably produce an ASYNC_DONE on a running pipeline, and the
    // watchdog's recovery path (forcing the pipeline to PAUSED) would then
    // fire in the middle of normal playback (the separate commit watchdog
    // only ends the in-flight state). It does not queue a seek of its own:
    // while a commit is in flight or an async op is busy it coalesces into
    // one follow-up commit through m_commitWanted. Only with
    // m_liveRefreshSeek (off by default) does it set m_refreshSeekAfterCommit
    // while paused, for one refresh seek after the LAST commit lands.
    void commitTrackActivation();

    void applyTrackVolume(const QString &trackId);
    void reapplyAllTrackVolumes();

    GESPipeline *m_pipeline;
    GESTimeline *m_timeline;
    QMap<QString, GESLayer*> m_layers; // trackId -> GESLayer mapping

    // UI track ids whose VIDEO contribution / AUDIO contribution is
    // switched off. Kept here rather than read back from GES so the
    // state survives ensureLayers() recreating a layer and
    // destroyPipeline()/createPipeline() rebuilding the whole graph.
    QSet<QString> m_hiddenVideoTracks;
    QSet<QString> m_mutedAudioTracks;
    QHash<QString, double> m_trackVolumes;   // track id -> linear gain; missing = 1.0
    QHash<QString, double> m_trackPans;      // track id -> -1..1;        missing = 0.0
    double m_masterVolume = 1.0;             // master gain (preview audio-filter)

    // Read by bus_sync_handler() on a GStreamer streaming thread while the
    // main thread may set/clear it - atomic, not a plain field.
    std::atomic<qulonglong> m_windowId;
    // qml6glsink spike state. m_glVideoItem is retained across
    // destroyPipeline()/createPipeline() (same rationale as m_windowId -
    // see setDecoderPreference()'s comment). m_glSinkBin is the GstBin
    // passed to ges_pipeline_preview_set_video_sink() (owns one ref, for
    // teardown); m_glSinkElement is the actual qml6glsink element inside
    // it - distinct because once wrapped, the bin itself has no "widget"
    // property. m_glSinkInstalled tracks whether the sink is currently
    // installed AND reached GST_STATE_READY (checked explicitly - GES
    // logs a failed activation but does not report it to the caller).
    QQuickItem *m_glVideoItem = nullptr;
    GstElement *m_glSinkBin = nullptr;
    GstElement *m_glSinkElement = nullptr;
    bool m_glSinkInstalled = false;
    // Last-picture hold over a full rebuild (holdFrame()/releaseHeldFrame()).
    void holdFrame();
    void releaseHeldFrame(const char *why);
    void maybeReleaseHeldFrame();
    void frameWatchNote(const QVariantMap &entry);
    bool m_frameHeld = false;
    int m_heldFrameSerial = 0;
    QTimer *m_holdTimeout = nullptr;
    QTimer *m_holdRelease = nullptr;
    // Until then (g_get_monotonic_time()) the sink's word that a picture came late goes no further.
    // The picture that waited in PAUSED is always "late" when playing starts, and for it the mixer
    // leaves out the next ones though they are ready (twice the lateness: 2-4 pictures, more when
    // the next clip begins just then). A probe on the sink's pad, which may outlive this object.
    static constexpr gint64 kStartGraceUs = 700000;
    std::shared_ptr<std::atomic<gint64>> m_lateWordsFrom = std::make_shared<std::atomic<gint64>>(0);
    // setFrameWatch() test seam (probe on m_glSinkElement's sink pad).
    gulong m_frameWatchProbe = 0;
    QMutex m_frameWatchMutex;
    QVariantList m_frameWatchLog;
    QElapsedTimer m_frameWatchClock;
    bool m_playing;
    qint64 m_position;
    qint64 m_pausedAt = -1;         // pause() is on its way: the playhead when it was asked for
    void settlePausedPosition();
    qint64 m_totalDuration;
    // Project frame duration in ms, kept in sync with the fps setClips()
    // applies to the video tracks' restriction caps - used to keep a
    // seek target strictly before the timeline's true last frame (see
    // seek()'s clamp).
    double m_frameDurationMs = 1000.0 / 30.0;
    // Last position a seek's ASYNC_DONE actually confirmed. Used by
    // asyncTimeoutCallback() to recover a wedged pipeline (a seek whose
    // target never prerolls - see TODO.txt's mpegpsdemux dead-zone
    // notes) by falling back to a position already known to work,
    // instead of leaving the pipeline stuck wherever the failed seek
    // left it.
    qint64 m_lastGoodSeekMs = -1;
    // Consecutive asyncTimeoutCallback() seek recoveries without a seek
    // ASYNC_DONE in between; capped so an unplayable "last good" position
    // cannot loop the watchdog forever.
    int m_seekRecoveryAttempts = 0;

    std::unique_ptr<ScrubAudio> m_scrub;   // audio scrub tap + side pipeline (owned)
    QTimer *m_positionTimer;
    QString m_decoderPreference;
    bool m_resumePlayAfterDecoderChange = false;
    // play() was called while a commit was pending and had to be dropped -
    // remembers to actually start playback once that commit completes,
    // instead of silently requiring the user to press play again.
    bool m_playRequestedAfterCommit = false;

    // Dead-reckoning playhead smoothing (continuous smoothing during NLE reconfiguration)
    double  m_drAnchorPos;          // Utolsó simított pozíció (ms)
    double  m_drAnchorTimeMs;       // drClockMs() az anchor rögzítésekor (monoton)
    QElapsedTimer m_drClock;        // Monotonic clock for dead reckoning (wall clock can jump)
    bool    m_drActive;             // Aktív-e a dead reckoning
    qint64  m_drLastPipelinePos;    // Előző pipeline query eredmény (stall detekció)
    int     m_skipSmoothingTicks;   // ASYNC_DONE után ennyi tick-ig pipeline 1:1 követés
    quint64 m_seekSerial = 0;       // seek()/stepSeek() calls (preview_frame: "user moved meanwhile")
    bool    m_transientSeek = false; // see transientSeek
    bool    m_isSeeking;            // Seek folyamatban: NE kérdezd a pipeline-t, pure DR

    // Pitivi-style async state management
    qint64 m_nextSeek;              // Elhalasztott seek pozíció (-1 ha nincs)
    bool m_nextSeekFast = false;    // Az elhalasztott seek fast(KEY_UNIT) kérés volt-e
    void seekImpl(qint64 positionMs, bool fast, bool scrub, bool queuedReplay = false);
    bool sendSeek(qint64 positionMs, GstSeekFlags flags, bool scrub);
    void awaitSeekOnSinks(guint32 seek);
    guint32 m_sentSeek = GST_SEQNUM_INVALID;   // seqnum of the seek whose ASYNC_DONE is awaited
    bool m_nextSeekScrub = false;   // The queued seek is a frame step (arm the audio scrub tap when it runs)
    bool m_refreshSeekAfterCommit = false;   // live effect toggle while paused: re-seek once its commit lands
    bool tryApplyLiveEffectChanges(const QVariantList &clips);
    bool tryApplyLiveTransitionChanges(const QVariantList &clips);
    quint64 m_liveTransitionUpdates = 0;
    quint64 m_fullRebuilds = 0;        // commitStats(): setClips() outcomes
    quint64 m_fastPathUpdates = 0;
    quint64 m_liveEffectUpdates = 0;
    bool m_commitWanted;            // Elhalasztott commit flag
    GlWorkload m_asyncGl, m_commitGl, m_prerollGl;   // slow (shader compile) or stuck?
    guint m_asyncTimeoutId;         // Async timeout source ID (0 ha nincs)
    bool m_wasEmpty;                // Timeline üres volt-e az utolsó commit-kor
    bool m_commitPending;           // Jelzi, hogy commit folyamatban van
    gulong m_commitedSignalId;      // A "commited" signal ID-ja a lecsatlakozáshoz

    // === Commit guard ===
    // GES merges overlapping ges_timeline_commit() calls (expected_commited
    // is reset, track handlers are disconnected by func), and NLE drops a
    // commit's COMMITED when a seek/EOS stack update supersedes it, so the
    // app must never have two commits in flight. issueCommit() is the ONLY
    // ges_timeline_commit() caller; m_commitInFlight stays set from issue
    // until the "commited" is processed (onCommitCompleted) or the commit
    // watchdog / a READY quiesce abandons it. While it is set, seeks are
    // queued in m_nextSeek, edits coalesce into m_commitWanted and clip
    // lists are deferred.
    enum class CommitKind { Full, Live };
    bool m_commitInFlight = false;          // a ges_timeline_commit() is issued, its "commited" not yet processed
    CommitKind m_inFlightKind = CommitKind::Live;
    QTimer *m_commitWatchdog = nullptr;     // single-shot; ends a commit whose "commited" never comes
    QElapsedTimer m_commitClock;
    quint64 m_commitsIssued = 0, m_commitsLanded = 0, m_commitsTimedOut = 0,
            m_commitsCoalesced = 0, m_strayCommited = 0, m_seekFailures = 0,
            m_asyncTimeouts = 0;
    int m_commitWatchdogLiveMs = 3000, m_commitWatchdogFullMs = 6000;
    // Refresh seek after a paused live commit. Off by default: the live
    // commit's own NLE stack update already re-prerolls the new frame
    // (measured: final no-seek frame correct), and a user seek right after
    // that refresh seek's ASYNC_DONE was measured to fail ("Seek failed").
    // GCS_LIVE_REFRESH_SEEK=1 re-enables it (A/B testing only).
    bool m_liveRefreshSeek = false;
    bool issueCommit(CommitKind kind, const char *reason);   // THE only ges_timeline_commit() caller
    void onCommitWatchdog();
    bool m_completingFromWatchdog = false;   // onCommitCompleted() called by the watchdog (count as timed out, not landed)
    void abandonInFlightCommitAfterReady(const char *where);  // after PAUSED->READY

    // === GESSource keep-alive (app-side workaround for a GES use-after-free) ===
    // ges_layer_remove_clip() drops the last refs on a clip's GESSources on
    // the main thread immediately, but NLE only queues the removal of their
    // nleobjects from the composition until the next commit, so the
    // source's uridecodebin can keep running and emit pad-added /
    // no-more-pads into GES callbacks (ges-source.c) whose user data is the
    // already-freed GESSource (two 2026-12-06 SIGSEGV core dumps). GES never
    // disconnects those handlers. Each GESSource of a removed clip is held by
    // ONE extra ref here and released on the main thread only once NLE has
    // really removed its nleobject: a later commit ended, the nleobject was
    // reset (stop == 0), it and every descendant are in NULL with no pending
    // state, and it has no parent. GCS_RETAIN_SOURCES=0 disables it.
    //
    // TODO(remove-when-fixed-upstream): this whole keep-alive (RetainedSource,
    // m_retainedSources, retainClipSources, removeClipFromLayer's retain call,
    // sweepRetainedSources, nleTreeIdle/elementIdle, onRetainedDisposed,
    // retainStats, the sweep timer and the GCS_DEV_*_DELAY_MS dev hook) is a
    // workaround for a GES bug, verified against GStreamer/GES 1.28.8. When we
    // move to a GES release where ges-source.c disconnects its pad-added /
    // no-more-pads handlers in dispose (or holds a ref/weak ref on the
    // GESSource for them), run tests/uaf_canary/uaf_canary.sh (it runs with
    // GCS_RETAIN_SOURCES=0 under the paused edit stress pattern; the
    // GCS_DEV_PADADDED_DELAY_MS / GCS_DEV_NOMOREPADS_DELAY_MS hooks widen the
    // race window for manual checks). If it no longer crashes, delete this
    // feature and go back to plain ges_layer_remove_clip(). Reminders: the
    // constructor warns when the running GES is newer than 1.28.8, and
    // scripts/build-gstreamer.sh prints a note when GST_VERSION changes.
    struct RetainedSource {
        GESTrackElement *element = nullptr;   // OWNED keep-alive ref
        GstElement *nleobject = nullptr;      // borrowed (owned by element)
        quint64 commitSerial = 0;             // m_commitsIssued at retain time
        qint64 sinceMs = 0;                   // m_retainClock at retain time
        bool warned = false;
    };
    QVector<RetainedSource> m_retainedSources;
    bool m_retainSources = true;    // GCS_RETAIN_SOURCES=0 disables (A/B baseline)
    bool m_retainDebug = false;     // GCS_RETAIN_DEBUG=1
    quint64 m_lastEndedCommitSerial = 0;
    quint64 m_retainedTotal = 0, m_releasedTotal = 0, m_retainedPeak = 0, m_retainStuckWarnings = 0;
    QTimer *m_retainSweepTimer = nullptr;   // single-shot 1000 ms fallback sweep
    QElapsedTimer m_retainClock;
    void retainClipSources(GESClip *clip);
    void removeClipFromLayer(GESLayer *layer, GESClip *clip);
    void sweepRetainedSources(const char *why, bool force);

    // === Deferred clip-list application (in-flight-commit guard) ===
    // setClips() destroys and rebuilds the ENTIRE GES clip graph. Doing
    // that while a previous commit is still being applied on GStreamer's
    // streaming thread freed GESTrackElements out from under decodebin's
    // still-running autoplug/stream-info callbacks - live SIGSEGV with
    // GES_IS_EXTRACTABLE / GES_IS_URI_SOURCE_ASSET assertion failures
    // inside a libffi closure. m_commitPending (cleared only once GES's
    // "commited" signal has actually fired) is the gate, together with
    // m_commitInFlight (any commit, including a live/track-activation one,
    // not yet confirmed); while either is set, an incoming clip list is
    // only snapshotted here and replayed later.
    // Only the newest snapshot is kept, deliberately: QML owns the full
    // clip list, so a newer list always supersedes an older one.
    QVariantList m_pendingClips;
    bool m_hasPendingClips = false;
    // setClips()'s own reentrancy guard - see the extensive comment at
    // that function's entry (Part J.4.4) for the exact mechanism this
    // defends against: a synchronous GES call made from inside setClips()
    // (ges_uri_clip_asset_request_sync(), no longer called here - discovery
    // runs on the AssetLoader thread) pumped the Qt/GLib event loop,
    // which can let a QTimer fire setClips() again before the outer call
    // returns.
    bool m_inSetClips = false;
    // True between setClips()'s quiesce (pipeline taken PAUSED -> READY before
    // a full teardown, see setClips) and the ASYNC_DONE that follows the
    // rebuild: that ASYNC_DONE is not a seek, and emitPosition() would read
    // ~0 from the freshly re-prerolled pipeline and move the playhead there
    // before the queued m_nextSeek restores it.
    bool m_restoreAfterQuiesce = false;

    // Preroll watchdog for full rebuilds (see startPrerollWatchdog()): armed
    // when a full teardown+rebuild starts, disarmed by the first ASYNC_DONE
    // after its commit. m_awaitingPreroll is set when the commit completes
    // (onCommitCompleted clears m_reloadingAssets BEFORE the pipeline has
    // actually prerolled, so that flag alone cannot tell "rebuilt" from
    // "rebuilt and playable").
    QTimer *m_prerollWatchdog = nullptr;
    bool m_awaitingPreroll = false;
    int m_watchdogStrikes = 0;
    void startPrerollWatchdog();
    void stopPrerollWatchdog();
    void onPrerollWatchdog();
    bool m_reloadingAssets = false;
    // Safety net: m_commitPending can be left set with no async watchdog
    // armed (busCallback's removeAsyncTimeout() on an unrelated ASYNC_DONE
    // disarms it before "commited" ever fires), which would otherwise make
    // the gate above swallow every later edit for the rest of the session.
    QTimer *m_pendingClipsTimer = nullptr;
    void applyPendingClips();   // main thread only

    // No-op short-circuit: if setClips() is called twice in a row with an
    // identical clip list (e.g. resetTimeline() followed immediately by
    // loadProjectJSON() re-applying the same empty list, or a drag that
    // ends exactly where it started), skip the entire teardown/rebuild/
    // commit cycle instead of paying its cost for a no-op result.
    // m_hasAppliedClips guards the very first call, where an empty
    // m_lastAppliedClips must NOT be treated as "already matches".
    QVariantList m_lastAppliedClips;
    bool m_hasAppliedClips = false;
    // Canvas (even-rounded size + fps) the track restriction caps were last
    // built with; a change forces the full rebuild in setClips().
    CanvasSpec m_builtCanvas{0, 0, 0, 0};
    // The canvas of the list setClips() is working on (m_builtCanvas is set only
    // at its end): what a nested timeline is built with.
    CanvasSpec m_nestedCanvas{0, 0, 0, 0};
    CanvasSpec m_ownCanvas{0, 0, 0, 0};     // setCanvas(); width 0 = the project's

    // URI -> GESAsset* cache, local to this engine. GES itself also caches
    // GESUriClipAsset by URI internally, but still pays a request/
    // main-context round-trip per call; this avoids that round-trip when
    // setClips() rebuilds the whole timeline and re-requests the same few
    // source files for every one of hundreds/thousands of clips. The asset
    // pointer is never released (see the INTENTIONALLY NOT UNREFFED comment
    // in setClips()) - caching it just means that leak is now bounded by
    // distinct source file count instead of (clip count x edit count).
    QHash<QString, GESAsset*> m_assetCache;

    // === Off-main-thread asset resolution (see AssetLoader.h) ===
    // setClips() never resolves a URI-clip asset itself: a path that is in
    // neither m_assetCache nor m_assetFailures is handed to m_assetLoader and
    // the clip list is parked in m_assetWaitClips (latest wins, like
    // m_pendingClips) until every result is in.
    struct AssetFailure { bool missing; QString error; };
    AssetLoader *m_assetLoader = nullptr;
    QHash<QString, AssetFailure> m_assetFailures;
    QVariantList m_assetWaitClips;
    bool m_hasAssetWaitClips = false;
    bool m_retryReload = false;       // next loader enqueue asks GES to reload failed assets
    QTimer *m_mediaStallTimer = nullptr;
    bool m_mediaLoadStalled = false;
    QString m_stalledMediaPath;
    QString m_stalledMediaMountRoot;
    bool m_mediaLoadBlocked = false;
    QString m_stallIgnorePath;        // stall dismissed by abortMediaLoad()
    QString m_lastAbandonedPath;
    QSet<QString> m_stallWarned;
    QStringList unresolvedAssetPaths(const QVariantList &clips) const;
    void onAssetLoaded(const QString &path, int status, quintptr asset, const QString &error, bool abandoned);
    void resumeAssetWait();
    void endRebuildIfIdle();
    void checkMediaStall();
    void setMediaStalled(bool stalled, const QString &path, bool blocked = false);

    // === Incremental-update scaffolding (Stage 4/5 prep, Step 1) ===
    // clipId -> the GESClip* actually sitting in a layer right now.
    // Borrowed pointers only: the layer owns the clip, we never ref/unref
    // it here (see the asset-ownership scar tissue above - the same
    // caution applies to clip lifetime). Rebuilt in full on every
    // setClips() call for now (behavior is unchanged - this step is pure
    // bookkeeping, no new fast path yet), but kept as its own map rather
    // than inferred from m_lastAppliedClips so a future incremental diff
    // has a ready clipId -> live object lookup.
    // GL timeline mode (see GlTimeline.h) - decided once, in createPipeline(),
    // because GES fixes it per video track at track creation.
    bool m_glMode = false;
    // Preview scale combo (1 = full). Read by the pipeline's
    // deep-element-added handler on streaming threads.
    std::atomic<int> m_previewScale{1};
    std::shared_ptr<NestedSource::PreviewState> m_nestedPreview;   // the same for the timelines inside
    bool applyEarlyPreviewScale();
    bool hasEarlyPreviewScale() const;
    // setPreviewScale() stopped playback for the size change: go on once the
    // seek back to the playhead is done.
    bool m_resumePlayAfterRescale = false;
    static void onDeepElementAdded(GstBin *, GstBin *, GstElement *element, gpointer self);
    QHash<QString, GESClip*> m_clipObjects;
    // clipId -> the engine-relevant field subset (itemPath/trackId/
    // startTime/durationSeconds/sourceOffset/hasVideo/hasAudio) for a clip
    // that ACTUALLY landed in GES. Deliberately separate from
    // m_lastAppliedClips: that records setClips()'s INPUT list (for the
    // byte-identical no-op short-circuit) and can include clips that were
    // later skipped (missing file, unknown track, refused placement) -
    // this map must only ever reflect what is really sitting in the GES
    // graph, since a future diff built against the wrong base would
    // permanently desync (an input clip recorded as "applied" but never
    // actually created would never be retried).
    QHash<QString, QVariantMap> m_appliedClips;

    // See setProjectDir() - resolves relative effect-asset paths (LUT
    // files, overlay images) embedded in a clip's effects JSON.
    QString m_projectDir;
    // For the grade calls above clipId may be ClipEffects::kTimelineGradeId.
    GstElement *gradeElement(const QString &clipId) const;
    void refreshTimelineGradePaths();
    bool gradeProbe(const QString &clipId, const QString &node, int width);
    bool gradeThumbs(const QString &clipId, bool on, int width);
    QString m_timelineGrade;      // JSON, see setTimelineGrade()
    GstElement *m_timelineGradeEl = nullptr;   // in m_glSinkBin (borrowed)
    QString m_nodeThumbClip;      // clip whose grade posts node thumbnails
    int m_nodeThumbWidth = 128;
    QString m_probeClip, m_probeNode;   // grade node input probe (setGradeProbe)
    int m_probeWidth = 960;
    QImage m_probeImage;                // newest probe picture, RGBA8888
    QImage m_probeKeyImage;             // the same frame's node key, or null
    QString m_probeImageNode;
    int m_probeRev = 0;

    // === Incremental-update scaffolding (Stage 4/5 prep, Step 2) ===
    // Master switch for the remove-only fast path in setClips(): when the
    // new clip list is exactly the previous applied set minus some
    // clipIds (no additions, no field changes on survivors), skip the
    // full teardown+rebuild and just ges_layer_remove_clip() the ones
    // that disappeared. Defaults on for live-testing; flip to false to
    // immediately fall back to the always-correct full rebuild if this
    // is ever suspected of causing a problem - see TODO.txt for the
    // staged rollout plan this is Step 2 of.
    bool m_incrementalRemoveEnabled = true;

    // === Incremental-update scaffolding (Stage 4/5 prep, Step 3) ===
    // Master switch for the add-only fast path: when the new clip list is
    // exactly the previous applied set plus some new clips (no removals,
    // no field changes on survivors), skip the full teardown+rebuild and
    // just add the new ones via addClipToGES(), leaving every existing
    // clip/layer untouched. Independent of m_incrementalRemoveEnabled so
    // either can be disabled on its own if one is ever suspected of
    // causing a problem.
    bool m_incrementalAddEnabled = true;

    // === Incremental-update scaffolding (Stage 4/5 prep, Step 4) ===
    // Master switch for in-place timing updates: when a surviving clip's
    // ONLY changes are startTime/durationSeconds/sourceOffset (same
    // itemPath/trackId/hasVideo/hasAudio), skip the full teardown+rebuild
    // and mutate the live GESClip in place via ges_timeline_element_
    // set_start/set_duration/set_inpoint instead of remove+re-add. This
    // is the step the whole "timeline scaling" initiative was actually
    // for - trims/drags no longer need to tear down and rebuild clips
    // they didn't touch. Independent of the other two flags.
    bool m_incrementalTrimEnabled = true;

    // === Incremental-update scaffolding (Stage 4/5 prep, Step 5) ===
    // Master switch for in-place track changes: when a surviving clip's
    // ONLY non-timing change is trackId (itemPath/hasVideo/hasAudio
    // unchanged), skip the full teardown+rebuild and re-parent it to its
    // new (already-existing) layer via ges_clip_move_to_layer_full()
    // instead of remove+re-add. Independent of the other flags.
    bool m_incrementalTrackChangeEnabled = true;

    // Single-clip GES placement, factored out of the full-rebuild add
    // loop so Step 3's add-only fast path can reuse the EXACT same logic
    // (file-exists check, layer lookup, trackType, asset cache/
    // request_sync, duration clamp + clipDurationClamped emit,
    // ges_layer_add_asset, m_clipObjects/m_appliedClips bookkeeping)
    // instead of a second, divergence-prone copy. Updates maxDuration
    // in place (never decreases it) if the added clip's end exceeds it.
    void addClipToGES(const QVariantMap &clipMap, qint64 &maxDuration);
    // Its "timeline" clip branch (NestedSource.h).
    void addNestedClip(const TimelineClip &clip, const QVariantMap &clipMap, qint64 &maxDuration);

    // Hidden, engine-owned metering effect (stage C2). Not part of the
    // clip's effect list in QML/project files; identified by the metadata
    // key kMeterMetaKey. One per audio clip, always at top-effect index 0
    // (last in the processing chain) so it measures AFTER the user's clip
    // effects. The level element's name encodes the clip id; the message
    // source name is mapped back to the clip's CURRENT track in
    // busCallback().
    void addMeterEffect(GESClip *clip, const QString &clipId);
    // Hidden, engine-owned pan effect (stage C3). Added BEFORE the meter
    // (so the meter measures the panned signal); identified by kPanMetaKey.
    void addPanEffect(GESClip *clip, const QString &clipId);
    // Applies m_trackPans to every clip of the given layer (audiopanorama
    // child property "panorama", a gfloat).
    void applyTrackPan(const QString &trackId);
    void reapplyAllTrackPans();

    // Pitivi-style helper methods
    bool isBusyAsync() const { return m_asyncTimeoutId != 0; }
    // Is there a clip in the GES timeline? An empty composition never prerolls,
    // so nothing done to the pipeline then reports ASYNC_DONE: waiting for it
    // only kept the engine "busy" until the watchdog, whose recovery could
    // throw the playhead back to an old position.
    bool hasLiveClips() const;
    void addAsyncTimeout(const char* reason, int timeoutSec = 3);
    // Millisecond-granularity variant for scrub seeks, where measured
    // real-world latency (p99 ~133ms) is far below addAsyncTimeout()'s
    // 1-second floor - a short, sub-second watchdog bounds how long any
    // single stuck scrub tick can freeze the UI.
    void addAsyncTimeoutMs(const char* reason, int timeoutMs);
    void removeAsyncTimeout();
    static gboolean asyncTimeoutCallback(gpointer data);
    void emitPosition();
    // Takes a PAUSED (or mid-async) pipeline to READY before a teardown that
    // cannot wait any longer (watchdog / fallback timer paths): deactivating
    // the pads stops the streaming threads that could still be running
    // decodebin/transition callbacks on the clips about to be destroyed.
    // Sets m_restoreAfterQuiesce on success. Returns true if it changed state.
    bool quiesceToReady(const char *reason);
    // Project canvas for a clip list (see the .cpp): the settings, with an
    // unresolved "auto" frame rate taken from the first video clip's media.
    CanvasSpec canvasFor(const QVariantList &clips) const;
    // pause()-like bookkeeping for paths that force the pipeline to NULL
    // behind play()/pause()'s back (GL sink teardown/reinstall).
    void resetPlaybackStateForForcedStop();
    void drResetAnchor(double posMs);
    double drClockMs() const { return m_drClock.nsecsElapsed() / 1e6; }
    // Moves the playhead once per drawn frame, see connectFrameTicks().
    void connectFrameTicks();
    void updatePlayPosition();
    QPointer<QQuickWindow> m_tickWindow;
    double m_lastFrameTickMs = -1e9;
    void drInvalidate();
    double drExpectedPosition() const;
    void ensureLayers(const QStringList &trackIds);
    static void applyDecoderRanks(const QString &decoder);

    // qml6glsink spike helpers.
    //
    // True once the video output (native window OR GL item, whichever
    // this build is using) is actually ready to receive frames. Replaces
    // the old `m_windowId != 0` check at every gate (play(),
    // onCommitCompleted()) so a GES pipeline built before the GL item
    // exists simply stays parked at GST_STATE_NULL - exactly the state
    // ges_pipeline_preview_set_video_sink() requires - instead of letting
    // GES's own NULL_TO_READY autoplug an autovideosink fallback behind
    // our back.
    bool videoOutputReady() const;
    // Installs m_glSinkBin via ges_pipeline_preview_set_video_sink().
    // Requires: m_pipeline non-null, m_glVideoItem non-null, pipeline in
    // GST_STATE_NULL (forces it there first if not - normally unreachable
    // since videoOutputReady() keeps playback from ever starting without
    // a sink, but a scene-graph invalidation could in principle re-enter
    // here with the pipeline already running), not already installed.
    // Returns false (and leaves m_glSinkInstalled false) if any of that
    // fails, so callers can tell a real failure from "already installed".
    bool installGLSink();
    // The "wake the pipeline up now that video output exists" sequence -
    // extracted from setWindowId() so setGLVideoItem() can reuse it
    // verbatim: refreshVideo() + force PAUSED + m_nextSeek = m_position +
    // addAsyncTimeout(). Also honours m_playRequestedAfterCommit, the same
    // way onCommitCompleted() does.
    void wakeUpForVideoOutput();
};

#endif // TIMELINEENGINE_H
