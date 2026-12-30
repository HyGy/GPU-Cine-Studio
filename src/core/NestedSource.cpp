#include "NestedSource.h"
#include "SeekFrame.h"
#include "PictureBuffers.h"
#include "ClipEffects.h"
#include "CutLayer.h"
#include "TimeConv.h"

#include <QDebug>
#include <QMutex>
#include <QSharedPointer>
#include <atomic>
#include <gst/audio/audio.h>

using ClipBuilder::Clip;

namespace NestedSource {

// Inner tracks are made on the main thread but may go away on any other one.
struct PreviewState {
    QMutex mutex;
    int divisor = 1;
    QList<GWeakRef *> tracks;

    ~PreviewState()
    {
        for (GWeakRef *r : tracks) drop(r);
    }
    static void drop(GWeakRef *r)
    {
        g_weak_ref_clear(r);
        delete r;
    }
    // The living ones, each with a reference for the caller.
    QList<GESTrack *> take()
    {
        QMutexLocker lock(&mutex);
        QList<GESTrack *> out;
        for (int i = tracks.size() - 1; i >= 0; --i) {
            if (gpointer t = g_weak_ref_get(tracks[i])) out << GES_TRACK(t);
            else drop(tracks.takeAt(i));
        }
        return out;
    }
};

Preview newPreview()
{
    return std::make_shared<PreviewState>();
}

static void applyDivisor(GESTrack *track, int divisor)
{
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(track), "preview-divisor"))      // GES without the patch
        g_object_set(track, "preview-divisor", divisor, nullptr);
}

void setDivisor(const Preview &preview, int divisor)
{
    preview->divisor = divisor;
    for (GESTrack *t : preview->take()) {
        applyDivisor(t, divisor);
        gst_object_unref(t);
    }
}

static void addTrack(const Preview &preview, GESTrack *track)
{
    if (!preview) return;
    applyDivisor(track, preview->divisor);
    for (GESTrack *t : preview->take()) gst_object_unref(t);      // forgets the dead ones
    auto *r = new GWeakRef;
    g_weak_ref_init(r, track);
    QMutexLocker lock(&preview->mutex);
    preview->tracks << r;
}

QList<int> outputWidths(const Preview &preview)
{
    QList<int> out;
    for (GESTrack *t : preview->take()) {
        GstCaps *caps = nullptr;
        int w = 0, divisor = 1;
        g_object_get(t, "restriction-caps", &caps, nullptr);
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(t), "preview-divisor")) g_object_get(t, "preview-divisor", &divisor, nullptr);
        gst_structure_get_int(gst_caps_get_structure(caps, 0), "width", &w);
        out << w / divisor;
        gst_caps_unref(caps);
        gst_object_unref(t);
    }
    return out;
}

} // namespace NestedSource

namespace {

struct Inner {
    QList<Clip> clips;
    NestedSource::Context ctx;
    GstClockTime end = 0;
};
using InnerPtr = QSharedPointer<Inner>;

GstClockTime endOf(const QList<Clip> &clips)
{
    GstClockTime end = 0;
    for (const Clip &c : clips) {
        const TimeConv::Span s = TimeConv::span(c.startTime, c.durationSeconds);
        end = qMax<GstClockTime>(end, s.start + s.duration);
    }
    return end;
}

// --- an empty canvas is transparent ---------------------------------------

// GES fills holes with opaque black; a hole in a nested timeline must show what
// is under the nested clip.
GstElement *transparentGap(GESTrack *track)
{
    GstCaps *caps = nullptr;
    g_object_get(track, "restriction-caps", &caps, nullptr);
    const bool gl = gst_caps_features_contains(gst_caps_get_features(caps, 0), "memory:GLMemory");
    GstElement *bin = gst_parse_bin_from_description(
        gl ? "videotestsrc pattern=solid-color foreground-color=0 ! video/x-raw,format=RGBA ! videorate ! glupload ! glcolorconvert ! capsfilter name=f"
           : "videotestsrc pattern=solid-color foreground-color=0 ! video/x-raw,format=RGBA ! videorate ! capsfilter name=f",
        TRUE, nullptr);
    GstElement *f = gst_bin_get_by_name(GST_BIN(bin), "f");
    g_object_set(f, "caps", caps, nullptr);
    gst_object_unref(f);
    gst_caps_unref(caps);
    return bin;
}

// The alpha of the result: src + dst * (1 - src), not glvideomixer's default.
void onMixerPad(GstElement *, GstPad *pad, gpointer)
{
    if (GST_PAD_IS_SINK(pad) && g_object_class_find_property(G_OBJECT_GET_CLASS(pad), "blend-function-src-alpha"))
        gst_util_set_object_arg(G_OBJECT(pad), "blend-function-src-alpha", "one");
}

// The CPU mixer picks a format without alpha when its inputs have none: the
// empty canvas would arrive opaque. Pinned to RGBA right behind the mixer.
void pinRgba(GstElement *mixer)
{
    GstPad *src = gst_element_get_static_pad(mixer, "src");
    GstPad *peer = src ? gst_pad_get_peer(src) : nullptr;
    GstObject *bin = gst_object_get_parent(GST_OBJECT(mixer));
    if (peer && bin && GST_IS_BIN(bin)) {
        GstElement *cf = gst_element_factory_make("capsfilter", nullptr);
        GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", nullptr);
        g_object_set(cf, "caps", caps, nullptr);
        gst_caps_unref(caps);
        gst_bin_add(GST_BIN(bin), cf);
        gst_pad_unlink(src, peer);
        GstPad *in = gst_element_get_static_pad(cf, "sink"), *out = gst_element_get_static_pad(cf, "src");
        if (gst_pad_link(src, in) != GST_PAD_LINK_OK || gst_pad_link(out, peer) != GST_PAD_LINK_OK)
            qWarning() << "NestedSource: mixer format could not be pinned";
        gst_object_unref(in);
        gst_object_unref(out);
        gst_element_sync_state_with_parent(cf);
    } else {
        qWarning() << "NestedSource: mixer without a peer, holes stay opaque";
    }
    if (peer) gst_object_unref(peer);
    if (bin) gst_object_unref(bin);
    if (src) gst_object_unref(src);
}

// The track's own mixer only: a transition's internal one stays as it is in any
// timeline.
void onDeepElement(GstBin *, GstBin *, GstElement *e, gpointer)
{
    GstElementFactory *f = gst_element_get_factory(e);
    const char *name = f ? GST_OBJECT_NAME(f) : "";
    const bool cpu = !g_strcmp0(name, "compositor");
    if (!cpu && g_strcmp0(name, "glvideomixerelement")) return;
    bool own = false;
    for (GstObject *o = GST_OBJECT_PARENT(e); o && !own; o = GST_OBJECT_PARENT(o))
        own = g_str_has_prefix(GST_OBJECT_NAME(o), "mixing-operation");
    if (!own) return;
    gst_util_set_object_arg(G_OBJECT(e), "background", "transparent");
    if (cpu) {
        pinRgba(e);
        return;
    }
    g_signal_connect(e, "pad-added", G_CALLBACK(onMixerPad), nullptr);
    gst_element_foreach_sink_pad(e, [](GstElement *el, GstPad *p, gpointer) -> gboolean {
        onMixerPad(el, p, nullptr);
        return TRUE;
    }, nullptr);
}

// --- the inner timeline -----------------------------------------------------

GESTimeline *buildTimeline(const Inner &in, GESTrackType type)
{
    const NestedSource::Context &ctx = in.ctx;
    const bool video = type == GES_TRACK_TYPE_VIDEO;
    GESTimeline *tl = ges_timeline_new();
    GESTrack *track = video ? GES_TRACK(ges_video_track_new()) : GES_TRACK(ges_audio_track_new());
    ges_timeline_add_track(tl, track);
    g_object_set(tl, "auto-transition", TRUE, nullptr);
    g_object_set(track, "mixing", TRUE, nullptr);
    if (video) {
        GstCaps *caps = ClipBuilder::canvasCaps(ctx.width, ctx.height, ctx.fpsNum, ctx.fpsDen, ctx.gl);
        ges_track_set_restriction_caps(track, caps);
        gst_caps_unref(caps);
        NestedSource::addTrack(ctx.preview, track);
        ges_track_set_create_element_for_gap_func(track, transparentGap);
        g_signal_connect(track, "deep-element-added", G_CALLBACK(onDeepElement), nullptr);
        SeekFrame::install(GST_ELEMENT(track));
    } else if (ctx.floatAudio) {
        GstCaps *caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, GST_AUDIO_NE(F32), nullptr);
        ges_track_update_restriction_caps(track, caps);      // rate and channels stay GES's own
        gst_caps_unref(caps);
    }

    QStringList trackIds;
    for (const Clip &c : in.clips)
        if (!trackIds.contains(c.trackId)) trackIds.append(c.trackId);
    QMap<QString, GESLayer *> layers;
    for (const QString &id : ClipBuilder::orderedTrackIds(trackIds)) layers[id] = ges_timeline_append_layer(tl);

    for (const Clip &c : in.clips) {
        GESLayer *layer = layers.value(c.trackId, nullptr);
        GESTrackType clipType;
        if (!layer || c.durationSeconds <= 0 || !ClipBuilder::trackTypeOf(c, &clipType)) continue;
        if (c.isTitle()) {
            if (!video) continue;
            QString err;
            GESAsset *asset = ClipBuilder::titleAsset(&err);
            GESClip *title = asset ? ClipBuilder::addTitle(layer, asset, c) : nullptr;
            if (title)
                ClipEffects::applyToClip(title, ClipBuilder::titleEffects(c.effects), ctx.projectDir, ctx.gl, ClipEffects::DisabledEffects::AddInactive);
            else
                qWarning() << "NestedSource: title clip left out" << c.clipId << err;
            continue;
        }
        if (c.isCut()) {
            if (video && !CutLayer::addClip(layer, c)) qWarning() << "NestedSource: clip refused" << c.clipId;
            continue;
        }
        clipType = GESTrackType(clipType & type);
        if (!clipType) continue;
        GESClip *added = nullptr;
        if (c.isNested()) {
            added = NestedSource::addClip(layer, c, clipType, ctx);
        } else {
            const QString path = ClipBuilder::localPath(c.itemPath);
            GESAsset *asset = ctx.asset(path);
            if (!asset) {
                qWarning() << "NestedSource: no media for" << path << "- clip left out";
                continue;
            }
            added = ClipBuilder::addMedia(layer, asset, c, clipType);
        }
        if (!added) {
            qWarning() << "NestedSource: clip refused" << c.clipId;
            continue;
        }
        ClipEffects::applyToClip(added, c.effects, ctx.projectDir, ctx.gl, ClipEffects::DisabledEffects::AddInactive);
        if (video) CutLayer::addTap(added, c);
        else ClipBuilder::applyTrackAudio(added, c);
    }

    // The picture or the sound may end before the timeline does, but the outer
    // clip needs data to the end: an invisible, silent clip.
    const GstClockTime have = ges_timeline_get_duration(tl);
    if (in.end > have) {
        GESClip *pad = GES_CLIP(ges_test_clip_new());
        g_object_set(pad, "start", have, "duration", in.end - have, "vpattern", GES_VIDEO_TEST_PATTERN_SOLID,
                     "mute", TRUE, nullptr);
        ges_layer_add_clip(ges_timeline_append_layer(tl), pad);
        if (GESTrackElement *e = ges_clip_find_track_element(pad, nullptr, GES_TYPE_VIDEO_SOURCE)) {
            ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(e), "alpha", 0.0, nullptr);
            gst_object_unref(e);
        }
    }
    ClipBuilder::applyTransitions(layers, in.clips);
    ges_timeline_commit(tl);
    return tl;
}

GQuark innerQuark()
{
    static const GQuark q = g_quark_from_static_string("gcs-nested-inner");
    return q;
}
void setInner(gpointer object, const InnerPtr &in)
{
    g_object_set_qdata_full(G_OBJECT(object), innerQuark(), new InnerPtr(in),
                            [](gpointer p) { delete static_cast<InnerPtr *>(p); });
}
InnerPtr innerOf(gpointer object)
{
    auto *p = static_cast<InnerPtr *>(g_object_get_qdata(G_OBJECT(object), innerQuark()));
    return p ? *p : InnerPtr();
}

std::atomic<int> s_alive{0};

// The bin around the inner timeline. It keeps back the message with which GES
// lets the outer track choose among the inner timeline's tracks: there is only
// one, and answering it (ges_timeline_send_event(), 1.28.8 and main of 2026-12)
// loses a reference to that track, which then stays forever with its decoders.
typedef struct { GstBin parent; } GcsNestedBin;
typedef struct { GstBinClass parent; } GcsNestedBinClass;
G_DEFINE_TYPE(GcsNestedBin, gcs_nested_bin, GST_TYPE_BIN)
static void gcs_nested_bin_class_init(GcsNestedBinClass *k)
{
    GST_BIN_CLASS(k)->handle_message = [](GstBin *bin, GstMessage *m) {
        if (gst_message_has_name(m, "ges-timeline-collection")) gst_message_unref(m);
        else GST_BIN_CLASS(gcs_nested_bin_parent_class)->handle_message(bin, m);
    };
}
static void gcs_nested_bin_init(GcsNestedBin *) {}

GstElement *createSource(GESSource *source, GESTrackType type)
{
    const InnerPtr in = innerOf(source);
    g_return_val_if_fail(in, nullptr);
    const NestedSource::Context &ctx = in->ctx;
    const bool video = type == GES_TRACK_TYPE_VIDEO, gl = video && ctx.gl;

    // GES's own source for a timeline: the inner composition runs inside the
    // outer pipeline and gets its seeks from the outer one.
    GESTimeline *timeline = buildTimeline(*in, type);
    ++s_alive;
    g_object_weak_ref(G_OBJECT(timeline), [](gpointer, GObject *) { --s_alive; }, nullptr);
    GstElement *bin = GST_ELEMENT(g_object_new(gcs_nested_bin_get_type(), nullptr));
    GstElement *last = gst_element_factory_make("gessrc", nullptr);
    gst_bin_add(GST_BIN(bin), last);      // before it gets the timeline, whose first message comes at once
    g_object_set(last, "timeline", timeline, nullptr);
    if (video) {
        // the queue gessrc has made for its pad
        const uint n = PictureBuffers::count(ctx.width, ctx.height, PictureBuffers::kNestedBytes);
        for (GList *l = GST_BIN_CHILDREN(last); l; l = l->next)
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(l->data), "max-size-buffers"))
                g_object_set(l->data, "max-size-buffers", n, nullptr);
    }
    const char *padName = video ? "video_0" : "audio_0";
    if (gl) {
        GstElement *straight = gst_element_factory_make("gccunpremult", nullptr);
        gst_bin_add(GST_BIN(bin), straight);
        if (!gst_element_link_pads(last, padName, straight, "sink"))
            qWarning() << "NestedSource: inner timeline not linked";
        last = straight;
        padName = "src";
    }
    GstPad *pad = gst_element_get_static_pad(last, padName);
    gst_element_add_pad(bin, gst_ghost_pad_new("src", pad));
    gst_object_unref(pad);
    return bin;
}

} // namespace

// --- GES types ---------------------------------------------------------------

typedef struct { GESVideoSource parent; } GcsNestedVideoSource;
typedef struct { GESVideoSourceClass parent; } GcsNestedVideoSourceClass;
G_DEFINE_TYPE(GcsNestedVideoSource, gcs_nested_video_source, GES_TYPE_VIDEO_SOURCE)
static void gcs_nested_video_source_class_init(GcsNestedVideoSourceClass *k)
{
    GES_SOURCE_CLASS(k)->create_source = [](GESSource *s) { return createSource(s, GES_TRACK_TYPE_VIDEO); };
    GES_VIDEO_SOURCE_CLASS(k)->ABI.abi.get_natural_size = [](GESVideoSource *s, gint *w, gint *h) -> gboolean {
        const InnerPtr in = innerOf(s);
        if (!in) return FALSE;
        *w = in->ctx.width;
        *h = in->ctx.height;
        return TRUE;
    };
}
static void gcs_nested_video_source_init(GcsNestedVideoSource *) {}

typedef struct { GESAudioSource parent; } GcsNestedAudioSource;
typedef struct { GESAudioSourceClass parent; } GcsNestedAudioSourceClass;
G_DEFINE_TYPE(GcsNestedAudioSource, gcs_nested_audio_source, GES_TYPE_AUDIO_SOURCE)
static void gcs_nested_audio_source_class_init(GcsNestedAudioSourceClass *k)
{
    GES_SOURCE_CLASS(k)->create_source = [](GESSource *s) { return createSource(s, GES_TRACK_TYPE_AUDIO); };
}
static void gcs_nested_audio_source_init(GcsNestedAudioSource *) {}

typedef struct { GESSourceClip parent; } GcsNestedClip;
typedef struct { GESSourceClipClass parent; } GcsNestedClipClass;
G_DEFINE_TYPE(GcsNestedClip, gcs_nested_clip, GES_TYPE_SOURCE_CLIP)
static GESTrackElement *nestedTrackElement(GESClip *clip, GESTrackType type)
{
    const InnerPtr in = innerOf(clip);
    const GType t = type == GES_TRACK_TYPE_VIDEO ? gcs_nested_video_source_get_type()
                    : type == GES_TRACK_TYPE_AUDIO ? gcs_nested_audio_source_get_type() : 0;
    if (!t || !in) return nullptr;
    auto *e = static_cast<GESTrackElement *>(g_object_new(t, "track-type", type, nullptr));
    setInner(e, in);
    // Setting the asset is what makes GES call create_source(), so it comes last.
    GESAsset *a = ges_asset_request(t, nullptr, nullptr);
    ges_extractable_set_asset(GES_EXTRACTABLE(e), a);
    gst_object_unref(a);
    return e;
}
static void gcs_nested_clip_class_init(GcsNestedClipClass *k)
{
    GES_CLIP_CLASS(k)->create_track_element = nestedTrackElement;
}
static void gcs_nested_clip_init(GcsNestedClip *) {}

namespace NestedSource {

GESClip *addClip(GESLayer *layer, const Clip &clip, GESTrackType type, const Context &ctx)
{
    InnerPtr in(new Inner);
    in->clips = ClipBuilder::fromList(clip.nestedClips);
    in->ctx = ctx;
    in->end = endOf(in->clips);
    if (!in->end) return nullptr;
    GESClip *c = GES_CLIP(g_object_new(gcs_nested_clip_get_type(), "supported-formats", type, nullptr));
    setInner(c, in);
    const TimeConv::Span span = ClipBuilder::placedSpan(clip);
    g_object_set(c, "start", span.start, "in-point", TimeConv::secToNs(clip.sourceOffset),
                 "duration", span.duration, nullptr);
    if (!ges_layer_add_clip(layer, c)) return nullptr;
    ClipBuilder::applySpeed(c, clip);
    return c;
}

GESTimeline *audioTimeline(const QVariantList &clips, const Context &ctx)
{
    Inner in;
    in.clips = ClipBuilder::fromList(clips);
    in.ctx = ctx;
    in.end = endOf(in.clips);
    return buildTimeline(in, GES_TRACK_TYPE_AUDIO);
}

static void collect(const QVariantList &clips, QStringList &out)
{
    for (const QVariant &v : clips) {
        const Clip c = ClipBuilder::fromMap(v.toMap());
        if (c.isNested()) {
            collect(c.nestedClips, out);
        } else if (!c.isTitle() && !c.isCut()) {
            const QString path = ClipBuilder::localPath(c.itemPath);
            if (!out.contains(path)) out << path;
        }
    }
}

int aliveCount()
{
    return s_alive;
}

QStringList mediaPaths(const QVariantList &clips)
{
    QStringList out;
    collect(clips, out);
    return out;
}

} // namespace NestedSource
