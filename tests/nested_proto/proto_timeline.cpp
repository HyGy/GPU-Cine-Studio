#include "proto_timeline.h"
#include "nested_source.h"
#include "core/ClipEffects.h"
#include "core/GesTransitions.h"
#include "core/TimeConv.h"
#include "core/TitleClips.h"
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QUrl>
#include <algorithm>

namespace Proto {

static bool isNested(const QJsonObject &c) { return c["clipKind"].toString() == "timeline"; }

bool load(const QString &path, Project &p)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    p.root = QJsonDocument::fromJson(f.readAll()).object();
    for (const QJsonValue &v : p.root["timelines"].toObject()["items"].toArray())
        p.timelines.insert(v.toObject()["id"].toString(), v.toObject());
    const QJsonObject prof = p.root["projectSettings"].toObject()["profile"].toObject();
    p.w = prof["width"].toInt(640); p.h = prof["height"].toInt(360);
    p.fpsN = qRound(prof["fps"].toString("25").toDouble());
    return !p.timelines.isEmpty();
}

static QJsonArray clipsOf(const Project &p, const QString &id)
{
    return p.timelines[id]["state"].toObject()["clips"].toArray();
}

bool hasCycle(const Project &p, const QString &from, QStringList path)
{
    if (path.contains(from)) return true;
    path << from;
    for (const QJsonValue &v : clipsOf(p, from))
        if (isNested(v.toObject()) && hasCycle(p, v.toObject()["timelineRef"].toString(), path)) return true;
    return false;
}

static QStringList sortedRows(const QJsonArray &clips)
{
    QStringList v, a;
    for (const QJsonValue &x : clips) {
        const QString id = x.toObject()["trackId"].toString();
        QStringList &l = id.startsWith('V') ? v : a;
        if (!l.contains(id)) l << id;
    }
    auto num = [](const QString &s) { return s.mid(1).toInt(); };
    std::sort(v.begin(), v.end(), [&](auto &x, auto &y) { return num(x) > num(y); });
    std::sort(a.begin(), a.end(), [&](auto &x, auto &y) { return num(x) < num(y); });
    return v + a;
}

// Keyframe times are relative to the clip's start.
static QString shiftKeyframes(const QString &effects, double cut)
{
    if (effects.isEmpty() || cut <= 0) return effects;
    std::function<QJsonValue(const QJsonValue &)> walk = [&](const QJsonValue &v) -> QJsonValue {
        if (v.isArray()) { QJsonArray o; for (auto x : v.toArray()) o << walk(x); return o; }
        if (!v.isObject()) return v;
        QJsonObject o = v.toObject();
        if (o.contains("kf")) {
            QJsonArray k;
            for (auto x : o["kf"].toArray()) { QJsonObject e = x.toObject(); e["t"] = e["t"].toDouble() - cut; k << e; }
            o["kf"] = k;
            return o;
        }
        for (auto it = o.begin(); it != o.end(); ++it) it.value() = walk(it.value());
        return o;
    };
    return QJsonDocument(walk(QJsonDocument::fromJson(effects.toUtf8()).array()).toArray()).toJson(QJsonDocument::Compact);
}

Flat flatten(const Project &p, const QString &timelineId)
{
    Flat out;
    const QJsonArray clips = clipsOf(p, timelineId);
    for (const QString &row : sortedRows(clips)) {
        QStringList sub;
        for (const QJsonValue &v : clips) {
            const QJsonObject c = v.toObject();
            if (c["trackId"].toString() != row) continue;
            if (!isNested(c)) { out.clips << c; continue; }
            const bool video = row.startsWith('V');
            const double in = c["sourceOffset"].toDouble(), dur = c["durationSeconds"].toDouble(),
                         at = c["startTime"].toDouble();
            if (!c["effects"].toString().isEmpty()) out.lost << "effects of nested clip " + c["clipId"].toString();
            if (c["hasTransition"].toBool()) out.lost << "transition of nested clip " + c["clipId"].toString();
            const Flat inner = flatten(p, c["timelineRef"].toString());
            out.lost << inner.lost;
            for (const QString &r : inner.rows)
                if (r.startsWith('V') == video && !sub.contains(r)) sub << r;
            for (const QJsonValue &iv : inner.clips) {
                QJsonObject i = iv.toObject();
                if (i["trackId"].toString().startsWith('V') != video) continue;
                const double s = i["startTime"].toDouble(), e = s + i["durationSeconds"].toDouble();
                const double s2 = qMax(s, in), e2 = qMin(e, in + dur);
                if (e2 - s2 <= 1e-6) continue;
                const double cut = s2 - s;
                if (i["hasTransition"].toBool()) {
                    const double t0 = e - i["transitionDuration"].toDouble();
                    if ((in > t0 && in < e) || (in + dur > t0 && in + dur < e))
                        out.lost << "transition cut by the nested clip's edge: " + i["clipId"].toString();
                    if (e2 < e) i["hasTransition"] = false;
                }
                i["effects"] = shiftKeyframes(i["effects"].toString(), cut);
                if (cut > 0 || e2 < e)
                    if (i["effects"].toString().contains("\"fade\"")) out.lost << "fade cut: " + i["clipId"].toString();
                if (i["clipKind"].toString() != "title")
                    i["sourceOffset"] = i["sourceOffset"].toDouble() + cut;
                i["startTime"] = at + s2 - in;
                i["durationSeconds"] = e2 - s2;
                i["trackId"] = row + "/" + i["trackId"].toString();
                i["clipId"] = c["clipId"].toString() + "/" + i["clipId"].toString();
                out.clips << i;
            }
        }
        for (const QString &r : sub) out.rows << row + "/" + r;
        out.rows << row;
    }
    return out;
}

static GstElement *transparentGap(GESTrack *track)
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

// The mixers of an inner track start from an empty canvas, and in GL they keep
// a proper "over" alpha (the default blend squares the source alpha). The
// composition takes its elements in later, so they are caught as they come.
static void onMixerPad(GstElement *, GstPad *pad, gpointer)
{
    if (gst_pad_get_direction(pad) == GST_PAD_SINK && g_object_class_find_property(G_OBJECT_GET_CLASS(pad), "blend-function-src-alpha"))
        gst_util_set_object_arg(G_OBJECT(pad), "blend-function-src-alpha", "one");
}
static void onDeepElement(GstBin *, GstBin *, GstElement *e, gpointer innerTrack)
{
    GstElementFactory *f = gst_element_get_factory(e);
    const char *name = f ? GST_OBJECT_NAME(f) : "";
    if (g_strcmp0(name, "compositor") && g_strcmp0(name, "glvideomixerelement")) return;
    // Only the track's own mixer: a transition's internal one stays as in any timeline.
    bool own = false;
    for (GstObject *o = GST_OBJECT_PARENT(e); o; o = GST_OBJECT_PARENT(o))
        own = own || g_str_has_prefix(GST_OBJECT_NAME(o), "mixing-operation");
    if (!own) return;
    if (innerTrack) g_object_set(e, "background", 3, nullptr);
    if (innerTrack) g_signal_connect(e, "pad-added", G_CALLBACK(onMixerPad), nullptr);
    if (innerTrack) gst_element_foreach_sink_pad(e, [](GstElement *el, GstPad *p, gpointer) -> gboolean { onMixerPad(el, p, nullptr); return TRUE; }, nullptr);
    if (!g_strcmp0(name, "compositor")) {
        // The CPU mixer picks a format without alpha when its inputs have none:
        // the empty canvas would arrive opaque. Pinned to RGBA behind the mixer.
        GstPad *src = gst_element_get_static_pad(e, "src"), *peer = src ? gst_pad_get_peer(src) : nullptr;
        GstElement *bin = GST_ELEMENT(gst_element_get_parent(e));
        if (peer && bin && GST_IS_BIN(bin)) {
            GstElement *cf = gst_element_factory_make("capsfilter", nullptr);
            GstCaps *c = gst_caps_from_string(g_getenv("NESTED_ALPHA") ? g_getenv("NESTED_ALPHA") : "video/x-raw,format=RGBA");
            g_object_set(cf, "caps", c, nullptr);
            gst_caps_unref(c);
            gst_bin_add(GST_BIN(bin), cf);
            gst_pad_unlink(src, peer);
            GstPad *cs = gst_element_get_static_pad(cf, "sink"), *co = gst_element_get_static_pad(cf, "src");
            if (gst_pad_link(src, cs) != GST_PAD_LINK_OK || gst_pad_link(co, peer) != GST_PAD_LINK_OK)
                g_printerr("nested: alpha capsfilter not linked\n");
            gst_object_unref(cs); gst_object_unref(co);
            gst_element_sync_state_with_parent(cf);
        } else g_printerr("nested: mixer without peer\n");
        if (peer) gst_object_unref(peer);
        if (bin) gst_object_unref(bin);
        if (src) gst_object_unref(src);
    }
    if (g_getenv("NESTED_DEBUG")) g_printerr("transparent %s in %s\n", name, GST_OBJECT_NAME(GST_OBJECT_PARENT(e)));
}

static gpointer p_true = GINT_TO_POINTER(1);
struct Inner { Project *p; QString id; };
static GESTimeline *buildInner(GESTrackType type, gpointer user)
{
    Inner *i = static_cast<Inner *>(user);
    return build(*i->p, i->id, type, true);
}

GESClip *nestedClip(Project &p, const QString &ref, int types)
{
    GcsNestedSpec *spec = g_new0(GcsNestedSpec, 1);
    spec->build = buildInner;
    spec->user = new Inner{&p, ref};
    spec->free_user = [](gpointer u) { delete static_cast<Inner *>(u); };
    spec->width = p.w; spec->height = p.h;
    return gcs_nested_clip_new(spec, GESTrackType(types));
}

GESTimeline *build(Project &p, const QString &timelineId, int types, bool inner)
{
    GESTimeline *tl = ges_timeline_new();
    if (types & GES_TRACK_TYPE_VIDEO) ges_timeline_add_track(tl, GES_TRACK(ges_video_track_new()));
    if (types & GES_TRACK_TYPE_AUDIO) ges_timeline_add_track(tl, GES_TRACK(ges_audio_track_new()));
    g_object_set(tl, "auto-transition", TRUE, nullptr);
    GList *tracks = ges_timeline_get_tracks(tl);
    for (GList *t = tracks; t; t = t->next) {
        GESTrack *track = GES_TRACK(t->data);
        g_object_set(track, "mixing", TRUE, nullptr);
        if (!GES_IS_VIDEO_TRACK(track)) continue;
        GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT, p.w,
                                            "height", G_TYPE_INT, p.h, "framerate", GST_TYPE_FRACTION, p.fpsN, p.fpsD, nullptr);
        if (p.gl) gst_caps_set_features_simple(caps, gst_caps_features_new("memory:GLMemory", nullptr));
        ges_track_set_restriction_caps(track, caps);
        gst_caps_unref(caps);
        // NESTED_PIN_ALL: every CPU timeline mixes in RGBA, not only the nested ones
        const bool in = inner && p.transparent;
        if (in) ges_track_set_create_element_for_gap_func(track, transparentGap);
        if (in || (!p.gl && g_getenv("NESTED_PIN_ALL"))) {
            g_signal_connect(track, "deep-element-added", G_CALLBACK(onDeepElement), in ? p_true : nullptr);
        }
    }
    g_list_free_full(tracks, gst_object_unref);

    QJsonArray clips = clipsOf(p, timelineId);
    QStringList rows = sortedRows(clips);
    if (!p.nested) {
        const Flat f = flatten(p, timelineId);
        clips = f.clips; rows = f.rows;
        for (const QString &l : f.lost) g_print("LOST %s\n", qPrintable(l));
    }
    QMap<QString, GESLayer *> layers;
    for (const QString &r : rows) layers[r] = ges_timeline_append_layer(tl);

    static GESAsset *titleAsset = ges_asset_request(GES_TYPE_TITLE_CLIP, nullptr, nullptr);
    static QHash<QString, GESAsset *> assets;
    QVector<GesTransitions::PendingTransition> pending;
    for (const QJsonValue &v : clips) {
        const QJsonObject c = v.toObject();
        GESLayer *layer = layers[c["trackId"].toString()];
        const TimeConv::Span s = TimeConv::span(c["startTime"].toDouble(), c["durationSeconds"].toDouble());
        const bool rowVideo = c["trackId"].toString().startsWith('V');
        // a V row with a linked A row: the audio comes from the A row
        int t = rowVideo ? GES_TRACK_TYPE_VIDEO : GES_TRACK_TYPE_AUDIO;
        t &= types;
        if (!t) continue;
        const GstClockTime in = TimeConv::secToNs(c["sourceOffset"].toDouble());
        GESClip *clip = nullptr;
        if (c["clipKind"].toString() == "title") {
            clip = ges_layer_add_asset(layer, titleAsset, s.start, 0, s.duration, GES_TRACK_TYPE_VIDEO);
            if (clip) TitleClips::applyToClip(clip, c["titleParams"].toString());
        } else if (isNested(c)) {
            clip = nestedClip(p, c["timelineRef"].toString(), t);
            g_object_set(clip, "start", s.start, "in-point", in, "duration", s.duration, nullptr);
            if (!ges_layer_add_clip(layer, clip)) clip = nullptr;
        } else {
            const QString path = QUrl(c["itemPath"].toString()).toLocalFile();
            GESAsset *&a = assets[path];
            if (!a) {
                GError *err = nullptr;
                gchar *uri = gst_filename_to_uri(path.toUtf8().constData(), nullptr);
                a = GES_ASSET(ges_uri_clip_asset_request_sync(uri, &err));
                g_free(uri);
                if (!a) { g_printerr("asset %s: %s\n", qPrintable(path), err ? err->message : "?"); continue; }
            }
            clip = ges_layer_add_asset(layer, a, s.start, in, s.duration, GESTrackType(t));
        }
        if (!clip) { g_print("REFUSED %s\n", qPrintable(c["clipId"].toString())); continue; }
        g_object_set_data_full(G_OBJECT(clip), "clip-id", g_strdup(qPrintable(c["clipId"].toString())), g_free);
        if (c["clipKind"].toString() != "title")
            ClipEffects::applyToClip(clip, c["effects"].toString(), QString(), p.gl, ClipEffects::DisabledEffects::AddInactive);
        const QString type = c["transitionType"].toString();
        if (c["hasTransition"].toBool() && type != "dissolve" && type != "crossfade" && !type.isEmpty())
            pending.append({c["trackId"].toString(), s.start + s.duration, type, 0, false});
    }
    if (inner) {
        // One half (picture or sound) can end before the timeline does; the
        // outer clip needs data up to the end: an invisible, silent clip.
        double end = 0;
        for (const QJsonValue &v : clips)
            end = qMax(end, v.toObject()["startTime"].toDouble() + v.toObject()["durationSeconds"].toDouble());
        const GstClockTime have = ges_timeline_get_duration(tl), want = TimeConv::secToNs(end);
        if (want > have) {
            GESClip *pad = GES_CLIP(ges_test_clip_new());
            g_object_set(pad, "start", have, "duration", want - have, "vpattern", GES_VIDEO_TEST_PATTERN_SOLID, "mute", TRUE, nullptr);
            ges_layer_add_clip(ges_timeline_append_layer(tl), pad);
            GESTrackElement *e = ges_clip_find_track_element(pad, nullptr, GES_TYPE_VIDEO_SOURCE);
            if (e) { ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(e), "alpha", 0.0, nullptr); gst_object_unref(e); }
        }
    }
    GesTransitions::applyTransitionTypes(layers, pending);
    GesTransitions::applyTransitionParams(layers, pending);
    ges_timeline_commit(tl);
    return tl;
}
}
