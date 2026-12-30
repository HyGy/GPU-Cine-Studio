#include "CutLayer.h"
#include "TimeConv.h"

#include <QDebug>

using ClipBuilder::Clip;

namespace {

const char *kChannel = "gcs-cut-channel";

QByteArray channelOf(GESClip *gesClip, QString clipId)
{
    if (clipId.endsWith(QLatin1String("~cut"))) clipId.chop(4);
    GESTimeline *tl = ges_timeline_element_get_timeline(GES_TIMELINE_ELEMENT(gesClip));      // the same clip is in a preview and in renders
    const QByteArray out = clipId.toUtf8() + '@' + QByteArray::number(quintptr(tl), 16);
    if (tl) gst_object_unref(tl);
    return out;
}

// --- GES types: a clip whose picture source is "gcccutsrc" ---------------------

typedef struct { GESVideoSource parent; GstElement *element; } GcsCutSource;
typedef struct { GESVideoSourceClass parent; } GcsCutSourceClass;
G_DEFINE_TYPE(GcsCutSource, gcs_cut_source, GES_TYPE_VIDEO_SOURCE)

// The place among the mixer's layers comes from GES as for any clip, the place
// on the canvas with the pictures: so the source has no framepositioner.
void setZorder(GESTimelineElement *e, guint32 priority)
{
    if (GstElement *el = reinterpret_cast<GcsCutSource *>(e)->element) g_object_set(el, "zorder", G_MAXUINT - priority, nullptr);
}

void gcs_cut_source_class_init(GcsCutSourceClass *k)
{
    GES_SOURCE_CLASS(k)->create_source = [](GESSource *s) -> GstElement * {
        auto *self = reinterpret_cast<GcsCutSource *>(s);
        GstElement *el = gst_element_factory_make("gcccutsrc", nullptr);
        g_object_set(el, "channel", static_cast<const char *>(g_object_get_data(G_OBJECT(s), kChannel)), nullptr);
        gst_object_replace(reinterpret_cast<GstObject **>(&self->element), GST_OBJECT(el));
        setZorder(GES_TIMELINE_ELEMENT(s), GES_TIMELINE_ELEMENT_PRIORITY(s));
        return el;
    };
    GES_VIDEO_SOURCE_CLASS(k)->ABI.abi.create_filters = [](GESVideoSource *, GPtrArray *, gboolean) -> gboolean { return TRUE; };
    GES_VIDEO_SOURCE_CLASS(k)->ABI.abi.get_natural_size = [](GESVideoSource *, gint *, gint *) -> gboolean { return FALSE; };
    GES_TIMELINE_ELEMENT_CLASS(k)->set_priority = [](GESTimelineElement *e, guint32 priority) -> gboolean {
        if (!GES_TIMELINE_ELEMENT_CLASS(gcs_cut_source_parent_class)->set_priority(e, priority)) return FALSE;
        setZorder(e, priority);
        return TRUE;
    };
    G_OBJECT_CLASS(k)->finalize = [](GObject *o) {
        gst_clear_object(&reinterpret_cast<GcsCutSource *>(o)->element);
        G_OBJECT_CLASS(gcs_cut_source_parent_class)->finalize(o);
    };
}
void gcs_cut_source_init(GcsCutSource *) {}

typedef struct { GESSourceClip parent; } GcsCutClip;
typedef struct { GESSourceClipClass parent; } GcsCutClipClass;
G_DEFINE_TYPE(GcsCutClip, gcs_cut_clip, GES_TYPE_SOURCE_CLIP)
void gcs_cut_clip_class_init(GcsCutClipClass *k)
{
    GES_CLIP_CLASS(k)->create_track_element = [](GESClip *clip, GESTrackType type) -> GESTrackElement * {
        if (type != GES_TRACK_TYPE_VIDEO) return nullptr;
        const GType t = gcs_cut_source_get_type();
        auto *e = static_cast<GESTrackElement *>(g_object_new(t, "track-type", type, nullptr));
        g_object_set_data_full(G_OBJECT(e), kChannel, g_strdup(static_cast<const char *>(g_object_get_data(G_OBJECT(clip), kChannel))), g_free);
        // Setting the asset is what makes GES call create_source(), so it comes last.
        GESAsset *a = ges_asset_request(t, nullptr, nullptr);
        ges_extractable_set_asset(GES_EXTRACTABLE(e), a);
        gst_object_unref(a);
        return e;
    };
}
void gcs_cut_clip_init(GcsCutClip *) {}

} // namespace

namespace CutLayer {

GESClip *addClip(GESLayer *layer, const Clip &clip)
{
    const TimeConv::Span span = TimeConv::span(clip.startTime, clip.durationSeconds);
    if (!clip.clipId.endsWith(QLatin1String("~cut"))) {
        GESClip *none = GES_CLIP(ges_test_clip_new());
        g_object_set(none, "start", span.start, "duration", span.duration, "vpattern", GES_VIDEO_TEST_PATTERN_SOLID, "mute", TRUE,
                     "supported-formats", GES_TRACK_TYPE_VIDEO, nullptr);
        if (!ges_layer_add_clip(layer, none)) return nullptr;
        if (GESTrackElement *e = ges_clip_find_track_element(none, nullptr, GES_TYPE_VIDEO_SOURCE)) {
            ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(e), "alpha", 0.0, nullptr);
            gst_object_unref(e);
        }
        return none;
    }
    GESClip *c = GES_CLIP(g_object_new(gcs_cut_clip_get_type(), "supported-formats", GES_TRACK_TYPE_VIDEO, nullptr));
    GESTimeline *tl = ges_layer_get_timeline(layer);        // borrowed (its timeline is not known to the clip yet)
    QString id = clip.clipId;
    id.chop(4);
    g_object_set_data_full(G_OBJECT(c), kChannel, g_strdup((id.toUtf8() + '@' + QByteArray::number(quintptr(tl), 16)).constData()), g_free);
    g_object_set(c, "start", span.start, "duration", span.duration, nullptr);
    return ges_layer_add_clip(layer, c) ? c : nullptr;
}

void addTap(GESClip *gesClip, const Clip &clip)
{
    if (!clip.hasVideo || clip.isTitle() || !TrackBetween::overTrack(clip.effects, TrackBetween::trackNumber(clip.trackId))) return;
    GESEffect *fx = ges_effect_new("gcccuttap");
    if (!fx) {
        qWarning() << "CutLayer: gcccuttap is missing";
        return;
    }
    ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(fx), "channel", channelOf(gesClip, clip.clipId).constData(), nullptr);
    GError *err = nullptr;
    if (!ges_clip_add_top_effect(gesClip, GES_BASE_EFFECT(fx), 0, &err)) {
        // fx is already finalized by GES here: see TimelineEngine::addMeterEffect().
        qWarning() << "CutLayer: the tap could not be added:" << clip.clipId << (err ? err->message : "unknown error");
        if (err) g_error_free(err);
        return;
    }
    ClipBuilder::ownEffectAdded(gesClip);
}

} // namespace CutLayer
