#include "ClipBuilder.h"
#include "SeekFrame.h"
#include "GesTransitions.h"
#include "TimeConv.h"
#include "TitleClips.h"

#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDebug>
#include <algorithm>
#include <cmath>

namespace ClipBuilder {

Clip fromMap(const QVariantMap &m)
{
    Clip c;
    c.clipId = m.value("clipId").toString();
    c.itemPath = m.value("itemPath").toString();
    c.trackId = m.value("trackId").toString();
    c.startTime = m.value("startTime").toDouble();
    c.durationSeconds = m.value("durationSeconds").toDouble();
    c.sourceOffset = m.value("sourceOffset", 0.0).toDouble();
    c.speed = speedOf(m);
    c.hasVideo = m.value("hasVideo", true).toBool();
    c.hasAudio = m.value("hasAudio", true).toBool();
    c.trackVolume = m.value("trackVolume", 1.0).toDouble();
    c.trackPan = m.value("trackPan", 0.0).toDouble();
    c.hasTransition = m.value("hasTransition", false).toBool();
    c.transitionDuration = m.value("transitionDuration", 0.0).toDouble();
    c.transitionType = m.value("transitionType", "").toString();
    c.transitionBorder = (uint) qMax(0, m.value("transitionBorder", 0).toInt());
    c.transitionInvert = m.value("transitionInvert", false).toBool();
    c.effects = m.value("effects", "").toString();
    c.clipKind = m.value("clipKind", "").toString();
    c.titleParams = m.value("titleParams", "").toString();
    c.nestedClips = m.value("nestedClips").toList();
    return c;
}

double speedOf(const QVariantMap &clip)
{
    const double s = clip.value(QStringLiteral("speed"), 1.0).toDouble();
    if (!(s > 0.0) || qAbs(s - 1.0) < 1e-6) return 1.0;
    return qBound(kMinSpeed, s, kMaxSpeed);
}

QList<Clip> fromList(const QVariantList &clips)
{
    QList<Clip> out;
    out.reserve(clips.size());
    for (const QVariant &v : clips) out.append(fromMap(v.toMap()));
    return out;
}

QString localPath(const QString &itemPath)
{
    return itemPath.startsWith(QLatin1String("file://")) ? itemPath.mid(7) : itemPath;
}

QStringList orderedTrackIds(const QStringList &trackIds)
{
    QStringList videoIds, audioIds;
    for (const QString &id : trackIds) {
        if (id.startsWith("V")) videoIds.append(id);
        else if (id.startsWith("A")) audioIds.append(id);
    }
    std::sort(videoIds.begin(), videoIds.end(), [](const QString &a, const QString &b) {
        // "V2^1": 2, 1
        const auto key = [](const QString &id) { return qMakePair(id.section('^', 0, 0).mid(1).toInt(), id.section('^', 1).toInt()); };
        return key(a) > key(b);
    });
    std::sort(audioIds.begin(), audioIds.end(), [](const QString &a, const QString &b) {
        return a.mid(1).toInt() < b.mid(1).toInt();
    });
    return videoIds + audioIds;
}

GstCaps *canvasCaps(int width, int height, int fpsNum, int fpsDen, bool gl)
{
    // format=RGBA pins the mixer output to RGB in both modes. GStreamer's
    // YUV->YUV conversion (videoconvert, compositor pad converters) ignores a
    // full/limited RANGE difference and merely relabels the caps, so a
    // full-range source (yuvj420p, e.g. drone/phone footage) used to reach the
    // encoder unsqueezed and mislabelled limited - over-contrasty - whenever
    // the mixer happened to stay in YUV (single opaque layer). With an alpha
    // overlay the mixer already switched to RGBA and the range was converted
    // correctly, so the background changed look while the overlay was present.
    // RGB conversion honours the range, so always going through RGBA makes the
    // result independent of the overlay - and the render equal to the preview.
    GstCaps *caps = gst_caps_new_simple("video/x-raw",
                                        "format", G_TYPE_STRING, "RGBA",
                                        "width", G_TYPE_INT, width,
                                        "height", G_TYPE_INT, height,
                                        "framerate", GST_TYPE_FRACTION, fpsNum, fpsDen,
                                        nullptr);
    // GL: frames stay in GLMemory from the decoder to the sink.
    if (gl) gst_caps_set_features_simple(caps, gst_caps_features_new("memory:GLMemory", nullptr));
    return caps;
}

GESAsset *titleAsset(QString *error)
{
    // ges_asset_request(GES_TYPE_TITLE_CLIP, NULL) + ges_layer_add_asset()
    // was VERIFIED LIVE against GES 1.24.2 in a standalone probe before
    // being written here (project policy: never assume a GES contract):
    // the asset is returned non-NULL, the clip lands on the layer with
    // the requested start/duration, child properties apply, and 50
    // add-then-remove cycles on a PAUSED pipeline ran clean (no crash,
    // no GLib criticals). The asset is deliberately NOT unreffed, for the
    // reason spelled out in TimelineEngine::addClipToGES() ("INTENTIONALLY
    // NOT UNREFFED") - and unlike the URI assets there, this one is a single
    // GES-internal asset, so it is requested once per process.
    static GESAsset *asset = nullptr;
    if (asset) return asset;
    GError *err = nullptr;
    asset = ges_asset_request(GES_TYPE_TITLE_CLIP, nullptr, &err);
    if (!asset && error) *error = err ? QString::fromUtf8(err->message) : QStringLiteral("unknown error");
    if (err) g_error_free(err);
    return asset;
}

QString titleEffects(const QString &effectsJson)
{
    QJsonArray out;
    for (const QJsonValue &v : QJsonDocument::fromJson(effectsJson.toUtf8()).array()) {
        const QString type = v.toObject().value(QLatin1String("type")).toString();
        if (type == QLatin1String("transform") || type == QLatin1String("fade")) out.append(v);
    }
    return out.isEmpty() ? QString() : QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

GESClip *addTitle(GESLayer *layer, GESAsset *asset, const Clip &clip)
{
    const TimeConv::Span span = TimeConv::span(clip.startTime, clip.durationSeconds);
    GESClip *added = ges_layer_add_asset(layer, asset, span.start, 0, span.duration, GES_TRACK_TYPE_VIDEO);
    if (added) TitleClips::applyToClip(added, clip.titleParams);
    return added;
}

bool trackTypeOf(const Clip &clip, GESTrackType *type)
{
    if (!clip.hasVideo && !clip.hasAudio) return false;
    *type = GESTrackType((clip.hasVideo ? GES_TRACK_TYPE_VIDEO : 0) | (clip.hasAudio ? GES_TRACK_TYPE_AUDIO : 0));
    return true;
}

static const char *kSpeedMeta = "gcs-speed";
static const char *kSpeedEffectsMeta = "gcs-speed-effects";

TimeConv::Span placedSpan(const Clip &clip)
{
    TimeConv::Span span = TimeConv::span(clip.startTime, clip.durationSeconds);
    if (clip.speed < 1.0) span.duration = qMax<GstClockTime>(1, GstClockTime(std::llround(double(span.duration) * clip.speed)));
    return span;
}

double speedOf(GESClip *gesClip)
{
    gdouble s = 1.0;
    return ges_meta_container_get_double(GES_META_CONTAINER(gesClip), kSpeedMeta, &s) ? s : 1.0;
}

int userEffectIndex(GESClip *gesClip)
{
    gint n = 0;
    return ges_meta_container_get_int(GES_META_CONTAINER(gesClip), kSpeedEffectsMeta, &n) ? n : 0;
}

void ownEffectAdded(GESClip *gesClip)
{
    ges_meta_container_set_int(GES_META_CONTAINER(gesClip), kSpeedEffectsMeta, userEffectIndex(gesClip) + 1);
}

bool applySpeed(GESClip *gesClip, const Clip &clip)
{
    if (qFuzzyCompare(clip.speed, 1.0)) return true;
    // GES's own "time effects": it knows what these two properties do to a clip's
    // length and to the media time (ges_effect_class_register_rate_property()).
    int added = 0;
    bool ok = true;
    const GESTrackType types = ges_clip_get_supported_formats(gesClip);
    for (const GESTrackType type : {GES_TRACK_TYPE_VIDEO, GES_TRACK_TYPE_AUDIO}) {
        if (!(types & type)) continue;
        GList *sources = ges_clip_find_track_elements(gesClip, nullptr, type, GES_TYPE_SOURCE);
        const bool there = sources != nullptr;
        const bool video = type == GES_TRACK_TYPE_VIDEO;
        if (video) for (GList *s = sources; s; s = s->next) SeekFrame::keepPictures(ges_track_element_get_element(GES_TRACK_ELEMENT(s->data)));
        g_list_free_full(sources, gst_object_unref);
        if (!there) continue;
        GESEffect *fx = ges_effect_new(video ? "videorate" : "pitch");
        if (!fx) {
            qWarning() << "ClipBuilder: no element for the speed of" << (video ? "the picture" : "the sound (soundtouch plugin)");
            ok = false;
            continue;
        }
        if (video) ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(fx), "rate", clip.speed, nullptr);
        else ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(fx), "tempo", gfloat(clip.speed), nullptr);
        GError *err = nullptr;
        if (!ges_clip_add_top_effect(gesClip, GES_BASE_EFFECT(fx), 0, &err)) {
            // fx is already finalized by GES here: see TimelineEngine::addMeterEffect().
            qWarning() << "ClipBuilder: the speed could not be set:" << clip.clipId << (err ? err->message : "unknown error");
            if (err) g_error_free(err);
            ok = false;
            continue;
        }
        ++added;    // GES has sunk the floating ref
    }
    ges_meta_container_set_double(GES_META_CONTAINER(gesClip), kSpeedMeta, clip.speed);
    ges_meta_container_set_int(GES_META_CONTAINER(gesClip), kSpeedEffectsMeta, added);
    if (clip.speed < 1.0) {
        const GstClockTime want = TimeConv::span(clip.startTime, clip.durationSeconds).duration;
        if (!ges_timeline_element_set_duration(GES_TIMELINE_ELEMENT(gesClip), want))
            qWarning() << "ClipBuilder: a slowed clip is shorter than wanted:" << clip.clipId;
    }
    return ok;
}

GESClip *addMedia(GESLayer *layer, GESAsset *asset, const Clip &clip, GESTrackType type)
{
    const TimeConv::Span span = placedSpan(clip);
    GESClip *added = ges_layer_add_asset(layer, asset, span.start, TimeConv::secToNs(clip.sourceOffset), span.duration, type);
    if (added) applySpeed(added, clip);
    return added;
}

void applyTrackAudio(GESClip *gesClip, const Clip &clip)
{
    if (clip.isTitle()) return;     // no audio source
    if (qAbs(clip.trackVolume - 1.0) > 0.0005) {
        GList *elems = ges_clip_find_track_elements(gesClip, NULL, GES_TRACK_TYPE_AUDIO, GES_TYPE_AUDIO_SOURCE);
        for (GList *e = elems; e; e = e->next)
            ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(e->data), "volume", clip.trackVolume, NULL);
        g_list_free_full(elems, gst_object_unref);
    }
    // audiopanorama AFTER the user's clip effects, same order as in the
    // preview. "panorama" is a gfloat property.
    if (qAbs(clip.trackPan) > 0.0005) {
        GESEffect *fx = ges_effect_new("audiopanorama name=gcspan method=simple");
        if (!fx) return;
        ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(fx), "panorama", (gfloat) clip.trackPan, NULL);
        GError *err = nullptr;
        if (!ges_clip_add_top_effect(gesClip, GES_BASE_EFFECT(fx), 0, &err)) {
            // fx is already finalized by GES here: see TimelineEngine::addMeterEffect().
            qWarning() << "ClipBuilder: pan effect could not be added:" << (err ? err->message : "unknown error");
            if (err) g_error_free(err);
        }
        // On success the floating ref is sunk by GES.
    }
}

void applyTransitions(const QMap<QString, GESLayer *> &layers, const QList<Clip> &clips)
{
    QVector<GesTransitions::PendingTransition> pending;
    for (const Clip &clip : clips) {
        if (!clip.hasTransition) continue;
        const QString &type = clip.transitionType;
        if (type.isEmpty() || type == QLatin1String("crossfade") || type == QLatin1String("dissolve")) continue;
        pending.append({ clip.trackId, TimeConv::secToNs(clip.startTime + clip.durationSeconds), type,
                         clip.transitionBorder, clip.transitionInvert });
    }
    GesTransitions::applyTransitionTypes(layers, pending);
    GesTransitions::applyTransitionParams(layers, pending);
}

} // namespace ClipBuilder
