#include "GesTransitions.h"

#include <QDebug>

namespace GesTransitions {

GESVideoStandardTransitionType nickToType(const QString &nick)
{
    if (nick.isEmpty() || nick == QLatin1String("dissolve") || nick == QLatin1String("crossfade"))
        return GES_VIDEO_STANDARD_TRANSITION_TYPE_CROSSFADE;

    GEnumClass *klass = (GEnumClass *)g_type_class_ref(GES_VIDEO_STANDARD_TRANSITION_TYPE_TYPE);
    GEnumValue *v = g_enum_get_value_by_nick(klass, nick.toUtf8().constData());
    GESVideoStandardTransitionType result = v
        ? static_cast<GESVideoStandardTransitionType>(v->value)
        : GES_VIDEO_STANDARD_TRANSITION_TYPE_CROSSFADE;
    if (!v) {
        qWarning() << "GesTransitions: unknown transition-type nick" << nick << "- falling back to crossfade";
    }
    g_type_class_unref(klass);
    return result;
}

void applyTransitionTypes(const QMap<QString, GESLayer *> &layers,
                           const QVector<PendingTransition> &pending,
                           GstClockTime toleranceNs)
{
    if (pending.isEmpty()) return;

    for (auto it = layers.constBegin(); it != layers.constEnd(); ++it) {
        const QString &trackId = it.key();
        GESLayer *layer = it.value();
        if (!layer) continue;

        GList *layerClips = ges_layer_get_clips(layer);
        for (GList *l = layerClips; l != nullptr; l = l->next) {
            if (!GES_IS_TRANSITION_CLIP(l->data)) continue;
            GESClip *tclip = GES_CLIP(l->data);
            if (!(ges_clip_get_supported_formats(tclip) & GES_TRACK_TYPE_VIDEO)) continue;

            GstClockTime tEnd = ges_timeline_element_get_start(GES_TIMELINE_ELEMENT(tclip))
                               + ges_timeline_element_get_duration(GES_TIMELINE_ELEMENT(tclip));

            for (const PendingTransition &p : pending) {
                if (p.trackId != trackId) continue;
                GstClockTime diff = tEnd > p.endTime ? tEnd - p.endTime : p.endTime - tEnd;
                if (diff > toleranceNs) continue;
                g_object_set(tclip, "vtype", nickToType(p.gesNick), NULL);
                break;
            }
        }
        g_list_free_full(layerClips, gst_object_unref);
    }
}

int applyTransitionParams(const QMap<QString, GESLayer *> &layers,
                          const QVector<PendingTransition> &pending,
                          GstClockTime toleranceNs)
{
    int applied = 0;
    if (pending.isEmpty()) return 0;

    for (auto it = layers.constBegin(); it != layers.constEnd(); ++it) {
        const QString &trackId = it.key();
        GESLayer *layer = it.value();
        if (!layer) continue;

        GList *layerClips = ges_layer_get_clips(layer);
        for (GList *l = layerClips; l != nullptr; l = l->next) {
            if (!GES_IS_TRANSITION_CLIP(l->data)) continue;
            GESClip *tclip = GES_CLIP(l->data);
            if (!(ges_clip_get_supported_formats(tclip) & GES_TRACK_TYPE_VIDEO)) continue;

            GstClockTime tEnd = ges_timeline_element_get_start(GES_TIMELINE_ELEMENT(tclip))
                               + ges_timeline_element_get_duration(GES_TIMELINE_ELEMENT(tclip));

            for (const PendingTransition &p : pending) {
                if (p.trackId != trackId) continue;
                GstClockTime diff = tEnd > p.endTime ? tEnd - p.endTime : p.endTime - tEnd;
                if (diff > toleranceNs) continue;
                // The video transition element(s) of the clip; the returned
                // reference is ours (transfer full).
                GESTrackElement *el = ges_clip_find_track_element(tclip, nullptr, GES_TYPE_VIDEO_TRANSITION);
                if (el) {
                    GValue vb = G_VALUE_INIT, vi = G_VALUE_INIT;
                    g_value_init(&vb, G_TYPE_UINT);
                    g_value_set_uint(&vb, p.border);
                    g_value_init(&vi, G_TYPE_BOOLEAN);
                    // the "invert" child property is the wipe element's own (smptealpha /
                    // gccwipe): GES's default is TRUE there, i.e. the type's normal
                    // direction. p.invert = "reverse the normal direction".
                    g_value_set_boolean(&vi, !p.invert);
                    const bool okB = ges_timeline_element_set_child_property(GES_TIMELINE_ELEMENT(el), "border", &vb);
                    const bool okI = ges_timeline_element_set_child_property(GES_TIMELINE_ELEMENT(el), "invert", &vi);
                    g_value_unset(&vb);
                    g_value_unset(&vi);
                    gst_object_unref(el);
                    if (okB && okI) ++applied;
                    else qWarning() << "GesTransitions: border/invert child property not settable on" << p.trackId;
                }
                break;
            }
        }
        g_list_free_full(layerClips, gst_object_unref);
    }
    return applied;
}

} // namespace GesTransitions
