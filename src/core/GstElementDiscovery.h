#pragma once

// Queries the GStreamer registry for actual video encoder/decoder factories
// instead of matching against a hand-maintained list of element names. Names
// are not stable across GStreamer releases - e.g. GStreamer 1.28 renamed the
// nvcodec plugin's CUDA-mode encoders from "nvcudah264enc"/"nvcudah265enc" to
// plain "nvh264enc"/"nvh265enc" (and renamed the old auto-GPU-select
// "nvh264enc" to "nvautogpuh264enc"), which silently broke any code that
// probed for the old literal names. Filtering by caps + backend plugin
// survives that kind of rename.

#include <QString>
#include <QStringList>
#include <QList>
#include <QMap>
#include <algorithm>
#include <gst/gst.h>

namespace GstElementDiscovery {

inline QString backendOfFeature(GstPluginFeature *feature)
{
    const gchar *plugin = gst_plugin_feature_get_plugin_name(feature);
    if (!plugin) return QStringLiteral("cpu");
    const QString name = QString::fromUtf8(plugin);
    if (name == QStringLiteral("nvcodec")) return QStringLiteral("nvidia");
    if (name == QStringLiteral("va")) return QStringLiteral("vaapi");
    return QStringLiteral("cpu");
}

// Factory names, highest GstRank first, for video codec elements whose
// relevant pad matches capsString, restricted to one backend
// ("nvidia"/"vaapi"/"cpu"). `type` must already include
// GST_ELEMENT_FACTORY_TYPE_ENCODER or _DECODER plus a MEDIA_* flag; `direction`
// is GST_PAD_SRC for encoders (caps come out) or GST_PAD_SINK for decoders
// (caps go in).
inline QStringList findVideoCodecFactories(GstElementFactoryListType type,
                                            const char *capsString,
                                            GstPadDirection direction,
                                            const QString &backend)
{
    QStringList result;
    GstCaps *caps = gst_caps_from_string(capsString);
    GList *all = gst_element_factory_list_get_elements(type, GST_RANK_NONE);
    GList *filtered = gst_element_factory_list_filter(all, caps, direction, FALSE);
    filtered = g_list_sort(filtered, (GCompareFunc)gst_plugin_feature_rank_compare_func);
    for (GList *it = filtered; it; it = it->next) {
        GstPluginFeature *feature = GST_PLUGIN_FEATURE(it->data);
        if (backendOfFeature(feature) == backend)
            result << QString::fromUtf8(gst_plugin_feature_get_name(feature));
    }
    gst_plugin_feature_list_free(filtered);
    gst_plugin_feature_list_free(all);
    gst_caps_unref(caps);
    // App policy for software encoders: x264enc/x265enc first (High profile,
    // the full property set), openh264enc only as the last resort (baseline
    // only, no key-int-max/speed-preset, and it stalls on profile=high).
    // The registry rank can't express this: RenderEngine pins every encoder
    // to the same rank at startup, so ties fall to registry order.
    if (backend == QLatin1String("cpu") && (type & GST_ELEMENT_FACTORY_TYPE_ENCODER)) {
        QStringList preferred, middle, last;
        for (const QString &n : result) {
            if (n == QLatin1String("x264enc") || n == QLatin1String("x265enc")) preferred << n;
            else if (n == QLatin1String("openh264enc")) last << n;
            else middle << n;
        }
        result = preferred + middle + last;
    }
    return result;
}

inline QStringList findEncoderFactories(const char *capsString, const QString &backend)
{
    return findVideoCodecFactories(GST_ELEMENT_FACTORY_TYPE_VIDEO_ENCODER,
                                    capsString, GST_PAD_SRC, backend);
}

inline QStringList findDecoderFactories(const char *capsString, const QString &backend)
{
    static const GstElementFactoryListType kVideoDecoder =
        (GstElementFactoryListType)(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO);
    return findVideoCodecFactories(kVideoDecoder, capsString, GST_PAD_SINK, backend);
}

// Every registered video decoder factory name for one backend, across all
// codecs - used to bulk rank-boost/demote decodebin's autoplug choice.
inline QStringList allDecoderFactories(const QString &backend)
{
    static const GstElementFactoryListType kVideoDecoder =
        (GstElementFactoryListType)(GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO);
    QStringList result;
    GList *all = gst_element_factory_list_get_elements(kVideoDecoder, GST_RANK_NONE);
    for (GList *it = all; it; it = it->next) {
        GstPluginFeature *feature = GST_PLUGIN_FEATURE(it->data);
        if (backendOfFeature(feature) == backend)
            result << QString::fromUtf8(gst_plugin_feature_get_name(feature));
    }
    gst_plugin_feature_list_free(all);
    return result;
}

// One physical decode device of a hardware backend and the decoder factories
// bound to it. GStreamer 1.28 registers the first device under the plain names
// (nvh264dec, vah264dec) and further ones under per-device names
// (nvh264device1dec, varenderD129h264dec); the device an element is bound to
// is only visible on an instance: "cuda-device-id" (nvcodec) / "device-path"
// (va), so the factories are instantiated once to read it.
struct DecodeDevice {
    QString backend;      // "nvidia" / "vaapi"
    QString key;          // CUDA device id ("0") / DRM render node ("/dev/dri/renderD128")
    QStringList factories;
};

inline QList<DecodeDevice> enumerateDecodeDevices(const QString &backend)
{
    QMap<QString, DecodeDevice> byKey;
    for (const QString &name : allDecoderFactories(backend)) {
        GstElement *e = gst_element_factory_make(name.toUtf8().constData(), nullptr);
        if (!e) continue;
        QString key;
        GObjectClass *k = G_OBJECT_GET_CLASS(e);
        if (backend == QLatin1String("nvidia") && g_object_class_find_property(k, "cuda-device-id")) {
            guint id = 0;
            g_object_get(e, "cuda-device-id", &id, nullptr);
            key = QString::number(id);
        } else if (backend == QLatin1String("vaapi") && g_object_class_find_property(k, "device-path")) {
            gchar *path = nullptr;
            g_object_get(e, "device-path", &path, nullptr);
            if (path) key = QString::fromUtf8(path);
            g_free(path);
        }
        gst_object_unref(e);
        if (key.isEmpty()) continue;
        DecodeDevice &d = byKey[key];
        d.backend = backend;
        d.key = key;
        d.factories << name;
    }
    QList<DecodeDevice> out;
    for (auto it = byKey.begin(); it != byKey.end(); ++it) {
        it->factories.sort();
        out << it.value();
    }
    std::sort(out.begin(), out.end(), [](const DecodeDevice &a, const DecodeDevice &b) {
        return a.key.size() != b.key.size() ? a.key.size() < b.key.size() : a.key < b.key;
    });
    return out;
}

// Every registered video encoder factory name, any backend - used to pin all
// encoders to a known rank before a render job sets its own preset-name.
inline QStringList allEncoderFactories()
{
    QStringList result;
    GList *all = gst_element_factory_list_get_elements(GST_ELEMENT_FACTORY_TYPE_VIDEO_ENCODER, GST_RANK_NONE);
    for (GList *it = all; it; it = it->next)
        result << QString::fromUtf8(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(it->data)));
    gst_plugin_feature_list_free(all);
    return result;
}

} // namespace GstElementDiscovery
