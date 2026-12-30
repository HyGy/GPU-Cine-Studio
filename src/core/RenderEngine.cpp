#include "RenderEngine.h"
#include "SeekFrame.h"
#include "SubtitlePainter.h"
#include "speech/SpeechLines.h"
#include <QSaveFile>
#include <atomic>
#include <QPointer>
#include <QCoreApplication>
#include <vector>
#include "GlWorkload.h"
#include "FrameRate.h"
#include "ClipEffects.h"
#include "CutLayer.h"
#include "ObjectLinks.h"
#include "voice/CleanVoice.h"
#include "GlDisplay.h"
#include "GlTimeline.h"
#include "TimeConv.h"
#include "GstElementDiscovery.h"
#include <QDebug>
#include <QHash>
#include <QFileInfo>
#include <QThread>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QSet>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/base/gstbasetransform.h>
#include <gst/pbutils/encoding-profile.h>
#include <algorithm>

// Must undef signals before including GES due to Qt/GLib conflict
#ifdef signals
#undef signals
#endif
#include <ges/ges.h>
#include "ClipBuilder.h"
#include "NestedSource.h"
#define signals Q_SIGNALS

namespace {

// Pins every registered video encoder to a known rank ONCE at startup,
// instead of being re-shuffled per render - rank is process-global state, so
// the old "boost the chosen encoder to PRIMARY+100 right before building the
// pipeline" trick made two simultaneous renders fight over which encoder
// either of them would get. The chosen encoder is now pinned per-job via the
// encoding profile's preset-name (encodebin skips every factory whose name
// differs), which is job-local and therefore safe to run concurrently.
void normaliseEncoderRanks()
{
    GstRegistry *registry = gst_registry_get();
    for (const QString &name : GstElementDiscovery::allEncoderFactories()) {
        GstPluginFeature *feature = gst_registry_lookup_feature(registry, name.toUtf8().constData());
        if (feature) {
            gst_plugin_feature_set_rank(feature, GST_RANK_SECONDARY);
            gst_object_unref(feature);
        }
    }
}

// --- codec family -----------------------------------------------------------
enum class CodecFamily { H264, H265, AV1, VP9 };

// The codec strings reaching here come straight from the UI combo box, and
// BackendManager has historically produced BOTH "H.265 (HEVC)" and plain
// "H.265" for the same thing - matching only the long spelling silently
// rendered H.264 when the user picked H.265 on the CPU device.
CodecFamily parseCodec(const QString &codec)
{
    const QString c = codec.toUpper();
    if (c.contains("265") || c.contains("HEVC")) return CodecFamily::H265;
    if (c.contains("AV1")) return CodecFamily::AV1;
    if (c.contains("VP9")) return CodecFamily::VP9;
    return CodecFamily::H264;
}

const char *codecCaps(CodecFamily f)
{
    switch (f) {
    case CodecFamily::H265: return "video/x-h265";
    case CodecFamily::AV1:  return "video/x-av1";
    case CodecFamily::VP9:  return "video/x-vp9";
    default:                return "video/x-h264";
    }
}

bool elementExists(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f) return false;
    gst_object_unref(f);
    return true;
}

// True when the named encoder factory's src pad template can produce
// video/x-h264,profile=high.
bool encoderSupportsH264High(const QString &factoryName)
{
    // openh264enc's src template advertises "high", but pinning profile=high
    // downstream makes the render stall forever (measured with GStreamer
    // 1.28.8: it only ever produces constrained-baseline). It stays unrequested.
    if (factoryName == QLatin1String("openh264enc")) return false;
    GstElementFactory *f = gst_element_factory_find(factoryName.toUtf8().constData());
    if (!f) return false;
    bool ok = false;
    GstCaps *high = gst_caps_from_string("video/x-h264,profile=(string)high");
    for (const GList *l = gst_element_factory_get_static_pad_templates(f); l; l = l->next) {
        GstStaticPadTemplate *t = static_cast<GstStaticPadTemplate *>(l->data);
        if (t->direction != GST_PAD_SRC) continue;
        GstCaps *tc = gst_static_caps_get(&t->static_caps);
        if (gst_caps_can_intersect(tc, high)) ok = true;
        gst_caps_unref(tc);
    }
    gst_caps_unref(high);
    gst_object_unref(f);
    return ok;
}

// Picks the encoder factory for (backend, codec) by querying the registry for
// whatever actually implements that caps on that backend's plugin right now,
// instead of matching a hand-maintained element-name list (which is what
// silently broke when GStreamer 1.28 renamed the nvcodec CUDA-mode encoders).
// Falls back to the software encoder when the hardware doesn't implement that
// codec (NVENC has no VP9 encoder; the VA plugin has no VP9 encoder either).
QString selectEncoderElement(const QString &backend, CodecFamily codec, QString *fellBackTo)
{
    const char *caps = codecCaps(codec);
    const bool isHardwareBackend = (backend == "nvidia" || backend == "vaapi");
    QStringList candidates = isHardwareBackend
        ? GstElementDiscovery::findEncoderFactories(caps, backend)
        : QStringList();
    for (const QString &c : candidates) {
        if (elementExists(c.toUtf8().constData())) return c;
    }

    const QStringList sw = GstElementDiscovery::findEncoderFactories(caps, "cpu");
    for (const QString &c : sw) {
        if (elementExists(c.toUtf8().constData())) {
            if (fellBackTo && isHardwareBackend) *fellBackTo = c;
            return c;
        }
    }
    return QString();
}

// The raw pixel format to force on the GES video track, derived from what the
// selected encoder's sink pad template ACTUALLY accepts in system memory.
// This used to be hardcoded as `nvidia ? NV12 : I420`, which is why every
// VA-API render died: vah264enc/vah265enc accept NV12 only (no I420), so GES
// could not link the timeline's video track to encodebin and the pipeline
// aborted with "Following encodebin pads are not linked" -> "general stream
// error".
QString pickPixelFormat(const QString &encoderElement, bool preferNV12)
{
    // Hardware encoders want NV12 (it is what the VA/NVENC surfaces are);
    // software encoders are happiest with I420, their native planar layout.
    static const char *const hwPrefs[] = { "NV12", "I420", "Y444", "P010_10LE", nullptr };
    static const char *const swPrefs[] = { "I420", "NV12", "Y444", "P010_10LE", nullptr };
    const char *const *prefs = preferNV12 ? hwPrefs : swPrefs;

    GstElementFactory *factory = gst_element_factory_find(encoderElement.toUtf8().constData());
    if (!factory) return QStringLiteral("I420");

    QString result;
    const GList *templates = gst_element_factory_get_static_pad_templates(factory);
    for (const GList *l = templates; l && result.isEmpty(); l = l->next) {
        GstStaticPadTemplate *tmpl = (GstStaticPadTemplate*)l->data;
        if (tmpl->direction != GST_PAD_SINK) continue;

        GstCaps *caps = gst_static_pad_template_get_caps(tmpl);
        for (guint i = 0; i < gst_caps_get_size(caps) && result.isEmpty(); ++i) {
            // Only plain system-memory caps are usable: GES hands the encoder
            // ordinary raw buffers, not VAMemory/DMABuf/CUDAMemory ones.
            GstCapsFeatures *feat = gst_caps_get_features(caps, i);
            if (feat && !gst_caps_features_is_any(feat)
                && !gst_caps_features_is_equal(feat, GST_CAPS_FEATURES_MEMORY_SYSTEM_MEMORY)) {
                continue;
            }
            const GValue *fv = gst_structure_get_value(gst_caps_get_structure(caps, i), "format");
            if (!fv) continue;
            for (int k = 0; prefs[k] && result.isEmpty(); ++k) {
                if (G_VALUE_HOLDS_STRING(fv)) {
                    if (g_strcmp0(g_value_get_string(fv), prefs[k]) == 0) result = prefs[k];
                } else if (GST_VALUE_HOLDS_LIST(fv)) {
                    for (guint j = 0; j < gst_value_list_get_size(fv); ++j) {
                        const GValue *e = gst_value_list_get_value(fv, j);
                        if (G_VALUE_HOLDS_STRING(e) && g_strcmp0(g_value_get_string(e), prefs[k]) == 0) {
                            result = prefs[k];
                            break;
                        }
                    }
                }
            }
        }
        gst_caps_unref(caps);
    }
    gst_object_unref(factory);
    return result.isEmpty() ? QStringLiteral("I420") : result;
}

// Type-correct encoder property setting.
//
// gst_encoding_profile_set_element_properties() takes a GstStructure whose
// field types must match the target element's property types exactly -
// g_object_set_property() does NOT deserialize strings into enums. The old
// code hardcoded types, which produced (on vah264enc):
//     unable to set property 'rate-control' of type
//     'GstVaEncoderRateControl_H264_renderD128' from value of type 'gchararray'
//     object class 'GstVaH264Enc' has no property named 'keyframe-period'
// Here the real GParamSpec is looked up on the real element and the value is
// deserialized into the property's own GType, so enums, uints, ints, booleans
// and strings all work, and a property the element doesn't have is skipped
// with a readable warning instead of a GLib critical.
void setEncoderProp(GstStructure *props, const QString &element,
                    const char *prop, const QString &value)
{
    GstElement *probe = gst_element_factory_make(element.toUtf8().constData(), nullptr);
    if (!probe) return;

    GParamSpec *pspec = g_object_class_find_property(G_OBJECT_GET_CLASS(probe), prop);
    if (!pspec) {
        qDebug() << "Render:" << element << "has no property" << prop << "- skipping";
        gst_object_unref(probe);
        return;
    }

    GValue v = G_VALUE_INIT;
    g_value_init(&v, pspec->value_type);
    if (gst_value_deserialize(&v, value.toUtf8().constData())) {
        gst_structure_set_value(props, prop, &v);
    } else {
        qWarning() << "Render: cannot convert" << value << "for" << element << prop
                   << "(" << g_type_name(pspec->value_type) << ")";
    }
    g_value_unset(&v);
    gst_object_unref(probe);
}

// --- Quality / speed options -------------------------------------------------
// One table per encoder family; ids are stable strings stored in the project
// file, labels/descriptions are UI text (see qualityOptions()). Measurements
// behind the choices: 4K footage, 20 Mbps, RTX 4070 laptop NVENC - without
// B-frames the preset barely changes quality, B-frames + look-ahead are the
// real quality lever and P5 is about 1.7x as fast as P7 (P7 = the slowest
// NVIDIA preset; at 20 Mbps it was not measurably sharper than P5).
enum class QualityFamily { None, Nvenc, Vaapi, X26x, Vp9 };

struct QualityOption {
    const char *id;
    const char *label;
    const char *shortLabel;
    const char *description;
    bool isDefault;
};

QualityFamily qualityFamilyFor(const QString &enc)
{
    if (enc.startsWith(QLatin1String("nv")) && enc.endsWith(QLatin1String("enc"))
            && enc != QLatin1String("nvjpegenc"))
        return QualityFamily::Nvenc;
    if (enc.startsWith(QLatin1String("va")) && enc.endsWith(QLatin1String("enc")))
        return QualityFamily::Vaapi;
    if (enc == QLatin1String("x264enc") || enc == QLatin1String("x265enc"))
        return QualityFamily::X26x;
    if (enc == QLatin1String("vp9enc")) return QualityFamily::Vp9;
    return QualityFamily::None;
}

QString qualityFamilyKey(QualityFamily f)
{
    switch (f) {
    case QualityFamily::Nvenc: return QStringLiteral("nvenc");
    case QualityFamily::Vaapi: return QStringLiteral("vaapi");
    case QualityFamily::X26x:  return QStringLiteral("x26x");
    case QualityFamily::Vp9:   return QStringLiteral("vp9");
    default:                   return QString();
    }
}

const QVector<QualityOption> &qualityOptionsFor(QualityFamily f)
{
    static const QVector<QualityOption> none;
    // All but "fastest" use B-frames + look-ahead; H.265 also uses two-pass
    // rate control in Balanced/High/Maximum (see applyQualityProps()).
    static const QVector<QualityOption> nvenc = {
        {"fastest", "Fastest", "P1",
         "Fastest encoding. Fine detail is slightly softer than \"High quality\" at the same bitrate. Good for drafts and previews.", false},
        {"balanced", "Balanced", "P4",
         "Almost the same quality as \"High quality\", a little faster. A good everyday choice.", false},
        {"high", "High quality (recommended)", "P5",
         "Best quality per bitrate in our tests. Uses B-frames and look-ahead; renders noticeably faster than the slowest setting.", true},
        {"maximum", "Maximum (P7, slowest)", "P7",
         "NVIDIA's most thorough preset, with B-frames and look-ahead. Takes the longest. In our tests at 20 Mbps it was not visibly sharper than \"High quality\".", false},
    };
    static const QVector<QualityOption> vaapi = {
        {"fastest", "Fastest", "TU7",
         "Asks the GPU driver for its fastest mode. Lowest quality at the same bitrate; use for drafts.", false},
        {"balanced", "Balanced (default)", "TU4",
         "The driver's standard trade-off between speed and quality.", true},
        {"quality", "Best quality", "TU1",
         "Asks the driver for its most thorough mode. Slowest; on many Intel GPUs the difference is small.", false},
    };
    static const QVector<QualityOption> x26x = {
        {"ultrafast", "Fastest", "ultrafast",
         "Much faster (about 4x), but clearly lower quality at the same bitrate. Drafts only.", false},
        {"veryfast", "Fast", "veryfast",
         "Noticeably faster than Medium (about 2x), with somewhat lower quality.", false},
        {"medium", "Medium (default)", "medium",
         "Standard x264/x265 trade-off.", true},
        {"slow", "Slow", "slow",
         "Slightly better quality at the same bitrate, takes noticeably longer.", false},
    };
    static const QVector<QualityOption> vp9 = {
        {"default", "Standard (default)", "cpu-used 4",
         "Standard VP9 speed. VP9 software encoding is slow at 4K.", true},
        {"quality", "Better quality (slower)", "cpu-used 2",
         "Slightly better quality, about twice as slow.", false},
    };
    switch (f) {
    case QualityFamily::Nvenc: return nvenc;
    case QualityFamily::Vaapi: return vaapi;
    case QualityFamily::X26x:  return x26x;
    case QualityFamily::Vp9:   return vp9;
    default:                   return none;
    }
}

// Resolves an id (unknown/empty -> the family's default).
QString resolveQualityId(QualityFamily f, const QString &id)
{
    const QVector<QualityOption> &opts = qualityOptionsFor(f);
    QString def;
    for (const QualityOption &o : opts) {
        if (id == QLatin1String(o.id)) return id;
        if (o.isDefault) def = QString::fromLatin1(o.id);
    }
    return def;
}

// Adds the speed/quality dependent encoder properties to `props`.
void applyQualityProps(GstStructure *props, const QString &enc, CodecFamily codec,
                       const QString &qualityId)
{
    const QualityFamily fam = qualityFamilyFor(enc);
    const QString id = resolveQualityId(fam, qualityId);
    switch (fam) {
    case QualityFamily::Nvenc: {
        const char *preset = "p5";
        bool bframes = true, lookahead = true;
        if (id == QLatin1String("fastest"))       { preset = "p1"; lookahead = false; }
        else if (id == QLatin1String("balanced")) { preset = "p4"; }
        else if (id == QLatin1String("maximum"))  { preset = "p7"; }
        setEncoderProp(props, enc, "preset", preset);
        // Baseline H.264 has no B-frames.
        if (bframes && !(codec == CodecFamily::H264 && !encoderSupportsH264High(enc)))
            setEncoderProp(props, enc, "bframes", "3");
        if (lookahead) {
            setEncoderProp(props, enc, "rc-lookahead", "16");
            setEncoderProp(props, enc, "b-adapt", "true");
        }
        // Quarter-resolution two-pass rate control: +0.2..0.4 dB on hard moving
        // 4K footage for ~8% speed, nothing on static footage. Measured H.265
        // only; it did NOT help H.264 (-0.3 dB) or AV1 (-0.1 dB), so skip those.
        // "full" two-pass is slower and not better than "quarter".
        if (codec == CodecFamily::H265 && (id == QLatin1String("balanced")
                || id == QLatin1String("high") || id == QLatin1String("maximum")))
            setEncoderProp(props, enc, "multi-pass", "two-pass-quarter");
        break;
    }
    case QualityFamily::Vaapi:
        if (id == QLatin1String("fastest")) setEncoderProp(props, enc, "target-usage", "7");
        else if (id == QLatin1String("quality")) setEncoderProp(props, enc, "target-usage", "1");
        break;
    case QualityFamily::X26x:
        setEncoderProp(props, enc, "speed-preset", id);
        break;
    case QualityFamily::Vp9:
        setEncoderProp(props, enc, "cpu-used", id == QLatin1String("quality") ? "2" : "4");
        break;
    default:
        break;
    }
    gchar *dump = gst_structure_to_string(props);
    qDebug() << "Render: quality" << id << "for" << enc << "->" << dump;
    g_free(dump);
}

// --- AV1 tier probe ---------------------------------------------------------
// av1parse first pushes caps with tier=main (before it has seen a sequence
// header) and, once the first frame is parsed, re-negotiates to the tier the
// ENCODER actually picked (NVENC picks tier=high at >=20 Mbps for 4K). Both
// mp4mux ("refused renegotiation") and encodebin's capsfilter reject that
// change, so the render died with "Internal data stream error" / not-negotiated.
// The tier cannot be queried from the encoder, so a tiny synchronous encode of
// a few frames with the SAME encoder properties reveals it; the result is then
// pinned in the profile's caps. Returns an empty string when the probe fails
// (caller falls back to unpinned caps).
QString probeAv1Tier(const QString &encoderElement, const GstStructure *props,
                     const QString &pixelFormat, int width, int height,
                     int fpsNum, int fpsDen)
{
    QString tier;
    GstElement *pipe = gst_pipeline_new("av1-tier-probe");
    GstElement *src = gst_element_factory_make("videotestsrc", nullptr);
    GstElement *cf = gst_element_factory_make("capsfilter", nullptr);
    GstElement *enc = gst_element_factory_make(encoderElement.toUtf8().constData(), nullptr);
    GstElement *parse = gst_element_factory_make("av1parse", nullptr);
    GstElement *sink = gst_element_factory_make("fakesink", nullptr);
    if (!pipe || !src || !cf || !enc || !parse || !sink) {
        for (GstElement *e : { src, cf, enc, parse, sink }) {
            if (e) { gst_object_ref_sink(e); gst_object_unref(e); }
        }
        if (pipe) gst_object_unref(pipe);
        return tier;
    }

    // Same element properties the render applies (typed per property already).
    if (props) {
        gst_structure_foreach(props, [](GQuark f, const GValue *v, gpointer ud) -> gboolean {
            g_object_set_property(G_OBJECT(ud), g_quark_to_string(f), v);
            return TRUE;
        }, enc);
    }

    GstCaps *raw = gst_caps_new_simple("video/x-raw",
        "format", G_TYPE_STRING, pixelFormat.toUtf8().constData(),
        "width", G_TYPE_INT, width, "height", G_TYPE_INT, height,
        "framerate", GST_TYPE_FRACTION, fpsNum, fpsDen, nullptr);
    g_object_set(cf, "caps", raw, nullptr);
    gst_caps_unref(raw);
    g_object_set(src, "num-buffers", 8, nullptr);
    g_object_set(sink, "sync", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(pipe), src, cf, enc, parse, sink, nullptr);
    if (gst_element_link_many(src, cf, enc, parse, sink, nullptr)
            && gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND,
            GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
            GstPad *pad = gst_element_get_static_pad(parse, "src");
            GstCaps *cur = pad ? gst_pad_get_current_caps(pad) : nullptr;
            if (cur && gst_caps_get_size(cur) > 0) {
                const gchar *t = gst_structure_get_string(gst_caps_get_structure(cur, 0), "tier");
                if (t) tier = QString::fromUtf8(t);
            }
            if (cur) gst_caps_unref(cur);
            if (pad) gst_object_unref(pad);
        } else {
            qWarning() << "Render: AV1 tier probe failed or timed out";
        }
        if (msg) gst_message_unref(msg);
        gst_object_unref(bus);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    return tier;
}

} // namespace

// ===========================================================================
// RenderJob
// ===========================================================================

RenderJob::RenderJob(int id, const QString &outputPath, const QVariantMap &settings, QObject *parent)
    : QObject(parent)
    , m_id(id)
    , m_outputPath(outputPath)
    , m_settings(settings)
{
    m_projectDir = settings.value("projectDir", "").toString();
    m_backendKey = settings.value("gpuEncoder", "cpu").toString();

    m_timer = new QTimer(this);
    m_timer->setInterval(500);
    connect(m_timer, &QTimer::timeout, this, &RenderJob::tick);
}

RenderJob::~RenderJob()
{
    destroyPipeline();
}

// Retunes the videoscale that encodebin inserts in front of the encoder.
// encodebin hard-codes `method=4-tap add-borders=TRUE` (gstencodebasebin.c);
// the borders would add black bars whenever the output aspect differs from the
// mixed one by a rounding hair (3840x1640 -> 1280x546). We want a plain
// stretch with a better filter. Runs from a "deep-element-added" handler on
// the pipeline, only for scalers living inside the encodebin (GES' own
// per-clip scalers are untouched); property sets only.
namespace {
bool hasAncestorNamed(GstObject *obj, const char *name)
{
    for (GstObject *p = GST_OBJECT_PARENT(obj); p; p = GST_OBJECT_PARENT(p)) {
        if (GST_OBJECT_NAME(p) && g_strcmp0(GST_OBJECT_NAME(p), name) == 0) return true;
    }
    return false;
}

void tuneOutputScaler(GstElement *element)
{
    GstElementFactory *f = gst_element_get_factory(element);
    if (!f || g_strcmp0(GST_OBJECT_NAME(f), "videoscale") != 0) return;
    if (!hasAncestorNamed(GST_OBJECT(element), "internal-encodebin")) return;
    // method 3 = lanczos. n-threads is deliberately left unset: 1.28's
    // videoconvertscale then uses the shared task pool at full width.
    g_object_set(element, "method", 3, "add-borders", FALSE, nullptr);
    qDebug() << "Render: output scaler" << GST_OBJECT_NAME(element) << "set to lanczos, no borders";
}

void onDeepElementAdded(GstBin *, GstBin *, GstElement *element, gpointer)
{
    tuneOutputScaler(element);
}
} // namespace

static void installOutputScalerTuner(GstElement *pipeline)
{
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue v = G_VALUE_INIT;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &v)) {
        case GST_ITERATOR_OK:
            tuneOutputScaler(GST_ELEMENT(g_value_get_object(&v)));
            g_value_reset(&v);
            break;
        case GST_ITERATOR_RESYNC:
            gst_iterator_resync(it);
            break;
        default:
            done = true;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
}

// --- GL timeline render -----------------------------------------------------
// In GL timeline mode the render runs the SAME GES graph as the preview (GL
// source chains, GPU effects, glvideomixer; the video track outputs
// memory:GLMemory RGBA at the canvas size) and converts to YUV exactly once,
// on the GPU, right before encodebin: this bin becomes the patched
// GESPipeline's "render-video-filter" (patches/ges-gl-mode.patch), which
// sits between the track's tee and encodebin. Its output caps match the
// encoding profile's restriction caps (format, bt709), so encodebin's own
// videoconvert elements stay in passthrough and only its videoscale (output
// size != canvas) and videorate work, on the already converted frames.
namespace {

// Name of the filter bin inside the render pipeline (test tap, logs).
const char *const kRenderFilterName = "gcs-render-filter";

// What works on the finished RGBA picture before the conversion, in this order:
// the grade of the whole timeline, the burnt-in subtitles (each may be nullptr).
using Front = QList<GstElement *>;

// Takes them into `bin` in front of `next`; returns the first element of the chain.
GstElement *putInFront(GstElement *bin, GstElement *next, const Front &front)
{
    for (int i = front.size() - 1; i >= 0; --i) {
        if (!front[i]) continue;
        gst_bin_add(GST_BIN(bin), front[i]);
        if (next && !gst_element_link(front[i], next)) return nullptr;
        next = front[i];
    }
    return next;
}

void dropFront(const Front &front)
{
    for (GstElement *e : front)
        if (e) { gst_object_ref_sink(e); gst_object_unref(e); }
}

GstElement *makeGlRenderFilter(const QString &format, const Front &front, QString *error)
{
    // glcolorconvert ! GLMemory,<format>,bt709 ! gldownload ! <format>,bt709
    // (built by hand: the gst_parse_bin_from_description() form of this,
    // with the memory:GLMemory capsfilter, failed to parse in testing).
    GstElement *conv = gst_element_factory_make("glcolorconvert", nullptr);
    GstElement *glCaps = gst_element_factory_make("capsfilter", nullptr);
    GstElement *download = gst_element_factory_make("gldownload", nullptr);
    GstElement *sysCaps = gst_element_factory_make("capsfilter", nullptr);
    if (!conv || !glCaps || !download || !sysCaps) {
        for (GstElement *e : { conv, glCaps, download, sysCaps })
            if (e) { gst_object_ref_sink(e); gst_object_unref(e); }
        dropFront(front);
        if (error) *error = QStringLiteral("glcolorconvert/gldownload/capsfilter missing");
        return nullptr;
    }
    const QByteArray fmt = format.toUtf8();
    GstCaps *sys = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmt.constData(),
                                       "colorimetry", G_TYPE_STRING, "bt709", nullptr);
    GstCaps *gl = gst_caps_copy(sys);
    gst_caps_set_features_simple(gl, gst_caps_features_new("memory:GLMemory", nullptr));
    g_object_set(glCaps, "caps", gl, nullptr);
    g_object_set(sysCaps, "caps", sys, nullptr);
    gst_caps_unref(gl);
    gst_caps_unref(sys);

    GstElement *bin = gst_bin_new(kRenderFilterName);
    gst_bin_add_many(GST_BIN(bin), conv, glCaps, download, sysCaps, nullptr);
    GstElement *first = putInFront(bin, conv, front);
    if (!gst_element_link_many(conv, glCaps, download, sysCaps, nullptr) || !first) {
        gst_object_ref_sink(bin);
        gst_object_unref(bin);
        if (error) *error = QStringLiteral("cannot link the GL output converter");
        return nullptr;
    }
    GstPad *pad = gst_element_get_static_pad(first, "sink");
    gst_element_add_pad(bin, gst_ghost_pad_new("sink", pad));
    gst_object_unref(pad);
    pad = gst_element_get_static_pad(sysCaps, "src");
    gst_element_add_pad(bin, gst_ghost_pad_new("src", pad));
    gst_object_unref(pad);
    return bin;
}

// The CPU timeline's counterpart: gcsrgbtoyuv ! <format>,bt709. videoconvert
// (encodebin's) would do the same step with a bias of up to 3 levels, see
// cpu/gstcsrgbtoyuv.c. nullptr = not possible for this format, encodebin's
// videoconvert does it.
GstElement *makeCpuRenderFilter(const QString &format, const Front &front)
{
    static const QStringList formats{ "I420", "NV12", "Y444", "I420_10LE", "P010_10LE" };
    GstElement *conv = formats.contains(format) ? gst_element_factory_make("gcsrgbtoyuv", nullptr) : nullptr;
    GstElement *capsf = conv ? gst_element_factory_make("capsfilter", nullptr) : nullptr;
    if (!conv || !capsf) {
        for (GstElement *e : { conv, capsf })
            if (e) { gst_object_ref_sink(e); gst_object_unref(e); }
        GstElement *last = nullptr;             // encodebin converts behind them
        for (GstElement *e : front) if (e) last = e;
        if (!last) return nullptr;
        GstElement *bin = gst_bin_new(kRenderFilterName);
        GstPad *in = gst_element_get_static_pad(putInFront(bin, nullptr, front), "sink"), *out = gst_element_get_static_pad(last, "src");
        gst_element_add_pad(bin, gst_ghost_pad_new("sink", in));
        gst_element_add_pad(bin, gst_ghost_pad_new("src", out));
        gst_object_unref(in);
        gst_object_unref(out);
        return bin;
    }
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, format.toUtf8().constData(),
                                        "colorimetry", G_TYPE_STRING, "bt709", nullptr);
    g_object_set(capsf, "caps", caps, nullptr);
    gst_caps_unref(caps);
    GstElement *bin = gst_bin_new(kRenderFilterName);
    gst_bin_add_many(GST_BIN(bin), conv, capsf, nullptr);
    gst_element_link(conv, capsf);
    GstPad *pad = gst_element_get_static_pad(putInFront(bin, conv, front), "sink");
    gst_element_add_pad(bin, gst_ghost_pad_new("sink", pad));
    gst_object_unref(pad);
    pad = gst_element_get_static_pad(capsf, "src");
    gst_element_add_pad(bin, gst_ghost_pad_new("src", pad));
    gst_object_unref(pad);
    return bin;
}

// Test seam (GCS_RENDER_TAP=<dir>, GCS_RENDER_TAP_FRAMES=<i,j,...>): dumps
// the listed output frames as they enter the render filter - i.e. the exact
// RGBA canvas (GL timeline: GLMemory) the timeline produced, before the YUV conversion -
// as <dir>/render_<i>.rgba (raw) + render_<i>.json (caps). Off unless set.
struct RenderTap {
    QString dir;
    QSet<qint64> frames;
    int fpsN = 30, fpsD = 1;
};

GstPadProbeReturn renderTapProbe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    auto *tap = static_cast<RenderTap *>(data);
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf || !GST_BUFFER_PTS_IS_VALID(buf)) return GST_PAD_PROBE_OK;
    const qint64 idx = qint64(gst_util_uint64_scale_round(GST_BUFFER_PTS(buf), tap->fpsN,
                                                          guint64(tap->fpsD) * GST_SECOND));
    if (!tap->frames.contains(idx)) return GST_PAD_PROBE_OK;
    tap->frames.remove(idx);
    GstCaps *caps = gst_pad_get_current_caps(pad);
    GstVideoInfo vinfo;
    if (!caps || !gst_video_info_from_caps(&vinfo, caps)) {
        if (caps) gst_caps_unref(caps);
        return GST_PAD_PROBE_OK;
    }
    GstVideoFrame frame;
    if (gst_video_frame_map(&frame, &vinfo, buf, GST_MAP_READ)) {
        const QString base = tap->dir + QStringLiteral("/render_%1").arg(idx);
        QFile f(base + QStringLiteral(".rgba"));
        if (f.open(QIODevice::WriteOnly)) {
            const int w = GST_VIDEO_FRAME_WIDTH(&frame), h = GST_VIDEO_FRAME_HEIGHT(&frame);
            const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
            const auto *px = static_cast<const char *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
            for (int y = 0; y < h; ++y) f.write(px + qint64(y) * stride, qint64(w) * 4);
        }
        gst_video_frame_unmap(&frame);
        gchar *cs = gst_caps_to_string(caps);
        QFile j(base + QStringLiteral(".json"));
        if (j.open(QIODevice::WriteOnly))
            j.write(QStringLiteral("{\"caps\": \"%1\", \"pts\": %2}\n")
                        .arg(QString::fromUtf8(cs).replace('"', '\''))
                        .arg(GST_BUFFER_PTS(buf)).toUtf8());
        g_free(cs);
        qDebug() << "Render tap: wrote frame" << idx;
    }
    gst_caps_unref(caps);
    return GST_PAD_PROBE_OK;
}

void installRenderTap(GstElement *filter, int fpsN, int fpsD)
{
    const QString dir = qEnvironmentVariable("GCS_RENDER_TAP");
    if (dir.isEmpty() || !filter) return;
    auto *tap = new RenderTap;
    tap->dir = dir;
    tap->fpsN = fpsN;
    tap->fpsD = fpsD;
    for (const QString &s : qEnvironmentVariable("GCS_RENDER_TAP_FRAMES").split(',', Qt::SkipEmptyParts))
        tap->frames.insert(s.trimmed().toLongLong());
    QDir().mkpath(dir);
    // behind the grade of the whole timeline, as the monitor shows it
    GstElement *grade = GST_IS_BIN(filter) ? gst_bin_get_by_name(GST_BIN(filter), "gcs-timeline-grade") : nullptr;
    GstPad *pad = grade ? gst_element_get_static_pad(grade, "src") : gst_element_get_static_pad(filter, "sink");
    if (grade) gst_object_unref(grade);
    if (!pad) { delete tap; return; }
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, renderTapProbe, tap,
                      [](gpointer d) { delete static_cast<RenderTap *>(d); });
    gst_object_unref(pad);
}

// Debug check (logged once the render runs): with the GL render filter in
// front, encodebin's videoconvert elements are expected to be passthrough -
// a non-passthrough one means a second colour conversion is happening.
void logEncodebinConverters(GstElement *pipeline)
{
    GstElement *encodebin = gst_bin_get_by_name(GST_BIN(pipeline), "internal-encodebin");
    if (!encodebin) return;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(encodebin));
    GValue v = G_VALUE_INIT;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &v)) {
        case GST_ITERATOR_OK: {
            GstElement *e = GST_ELEMENT(g_value_get_object(&v));
            GstElementFactory *f = gst_element_get_factory(e);
            const char *fn = f ? GST_OBJECT_NAME(f) : "";
            if (g_str_has_prefix(fn, "videoconvert") || g_strcmp0(fn, "videoscale") == 0
                    || g_strcmp0(fn, "videoconvertscale") == 0) {
                const bool pt = GST_IS_BASE_TRANSFORM(e)
                    && gst_base_transform_is_passthrough(GST_BASE_TRANSFORM(e));
                qDebug() << "Render: encodebin" << fn << GST_OBJECT_NAME(e)
                         << (pt ? "passthrough" : "ACTIVE");
            }
            g_value_reset(&v);
            break;
        }
        case GST_ITERATOR_RESYNC:
            gst_iterator_resync(it);
            break;
        default:
            done = true;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    gst_object_unref(encodebin);
}

} // namespace

bool RenderJob::start()
{
    qDebug() << "Render job" << m_id << "building pipeline, settings:" << m_settings;

    const QString format = m_settings.value("format", "MP4").toString();
    const QString codecStr = m_settings.value("codec", "H.264").toString();
    const QString resolutionStr = m_settings.value("resolution", "1920x1080").toString();
    const QString framerateStr = m_settings.value("framerate", "30 fps").toString();
    const int bitrateMbps = m_settings.value("bitrate", 50).toInt();
    const QString backend = m_backendKey;
    const CodecFamily codec = parseCodec(codecStr);
    // Speed/quality option id (per project, chosen in the render settings);
    // absent/unknown -> the encoder family's default.
    const QString qualityId = m_settings.value("quality").toString();

    int width = 0, height = 0, fpsNum = 30, fpsDen = 1;
    {
        // Expected form "WxH ..." (e.g. "3840x1600 (Project)"). Anything else
        // fails the job instead of silently rendering 1920x1080.
        const QStringList dim = resolutionStr.split(" ").first().split("x");
        if (dim.size() == 2) {
            bool okW = false, okH = false;
            width = dim[0].toInt(&okW); height = dim[1].toInt(&okH);
            if (!okW || !okH) width = height = 0;
        }
        if (width <= 0 || height <= 0) {
            complete(false, QStringLiteral("Invalid render resolution \"%1\" (expected WxH)").arg(resolutionStr));
            return false;
        }
    }
    // Mixing size: the timeline is composited at the PROJECT canvas size, since
    // clip transforms (fposx/fposy/fwidth/fheight, keyframes) and the other
    // pixel-based effect parameters are absolute canvas pixels. The chosen
    // output size is applied afterwards, by encodebin's scaler (see
    // onDeepElementAdded). The canvas travels in the job's own settings (not
    // read from QSettings here) so a queued job still renders at the canvas
    // it was submitted with, even if the project changes meanwhile. Absent or
    // non-positive (profile "auto"/unknown) -> mix at the output size, which
    // is the pre-existing behaviour. Even-rounded exactly like the preview
    // (TimelineEngine::createTimeline).
    int mixWidth = width, mixHeight = height;
    {
        const int cw = m_settings.value("canvasWidth", 0).toInt();
        const int ch = m_settings.value("canvasHeight", 0).toInt();
        if (cw > 0 && ch > 0) {
            mixWidth = (cw + 1) & ~1;
            mixHeight = (ch + 1) & ~1;
        }
    }
    const bool needsOutputScale = (mixWidth != width || mixHeight != height);
    if (!FrameRate::parse(framerateStr, fpsNum, fpsDen)) {
        complete(false, QStringLiteral("Invalid render frame rate \"%1\" (expected e.g. \"23.98 fps\")").arg(framerateStr));
        return false;
    }
    m_targetFps = double(fpsNum) / double(fpsDen);

    QString fellBackTo;
    const QString encoderElement = selectEncoderElement(backend, codec, &fellBackTo);
    if (encoderElement.isEmpty()) {
        complete(false, QStringLiteral("No encoder available for %1").arg(codecStr));
        return false;
    }
    if (!fellBackTo.isEmpty()) {
        qWarning() << "Render job" << m_id << ":" << backend
                   << "has no hardware encoder for" << codecStr
                   << "- falling back to software" << encoderElement;
    }
    const QString pixelFormat = pickPixelFormat(encoderElement, fellBackTo.isEmpty() && backend != "cpu");
    qDebug() << "Render job" << m_id << "encoder:" << encoderElement
             << "pixel format:" << pixelFormat;

    m_renderStartTime = QDateTime::currentMSecsSinceEpoch();
    m_lastRealTime = m_renderStartTime;
    m_lastPositionSec = 0.0;
    m_progress = 0;

    // --- timeline -----------------------------------------------------------
    // The render uses the timeline mode the PREVIEW used when the job was
    // submitted ("glTimeline", captured by the QML from te.glMode), so the
    // exported frames come from the same graph as the ones on screen: GL
    // mode = GL source chains, GPU effects and glvideomixer, then one GL
    // RGBA->YUV conversion (makeGlRenderFilter()); CPU mode = the CPU
    // compositor, RGBA canvas, encodebin's videoconvert. GES picks the mode
    // per video track at creation, from GES_GL_MODE, and the mode must stay
    // set until the timeline is fully built (clips, effects,
    // auto-transitions, commit): track elements build their filter chain
    // before they have a track, and then read the env var (see
    // GesGlModeGuard). Restored on every exit path. A GL failure fails the
    // job; there is no silent CPU fallback (it would not match the preview).
    const bool glRender = m_settings.value("glTimeline", false).toBool() && GlTimeline::enabled();
    if (m_settings.value("glTimeline", false).toBool() && !glRender)
        qWarning() << "Render job" << m_id << ": GL timeline requested but unavailable - CPU timeline";
    qDebug() << "Render job" << m_id << "timeline mode:" << (glRender ? "GL" : "CPU");
    m_glRender = glRender;
    GlTimeline::GesGlModeGuard glModeGuard(glRender);
    GESTimeline *timeline = ges_timeline_new_audio_video();
    if (!timeline) {
        complete(false, QStringLiteral("Failed to create GES timeline"));
        return false;
    }
    SeekFrame::install(GST_ELEMENT(timeline));
    g_object_set(timeline, "auto-transition", TRUE, NULL);

    GList *tracks = ges_timeline_get_tracks(timeline);
    for (GList *tmp = tracks; tmp; tmp = tmp->next) {
        GESTrack *track = GES_TRACK(tmp->data);
        GESTrackType type = GES_TRACK_TYPE_UNKNOWN;
        g_object_get(track, "track-type", &type, nullptr);
        g_object_set(track, "mixing", TRUE, nullptr);
        if (type == GES_TRACK_TYPE_VIDEO) {
            // Exactly the preview's caps (TimelineEngine::setClips()).
            GstCaps *caps = ClipBuilder::canvasCaps(mixWidth, mixHeight, fpsNum, fpsDen, glRender);
            ges_track_set_restriction_caps(track, caps);
            gst_caps_unref(caps);
        }
    }
    g_list_free_full(tracks, gst_object_unref);

    QStringList trackIds;
    for (const Clip &clip : clips)
        if (!trackIds.contains(clip.trackId)) trackIds.append(clip.trackId);
    const QStringList orderedIds = ClipBuilder::orderedTrackIds(trackIds);
    QMap<QString, GESLayer*> layers;
    for (int i = 0; i < orderedIds.size(); i++) {
        GESLayer *layer = ges_timeline_append_layer(timeline);
        ges_layer_set_priority(layer, i);
        layers[orderedIds[i]] = layer;
    }

    for (const Clip &clip : clips) {
        const QString filePath = ClipBuilder::localPath(clip.itemPath);

        GESLayer *targetLayer = layers.value(clip.trackId, nullptr);
        if (!targetLayer) {
            qWarning() << "Render: Unknown trackId:" << clip.trackId << "- skipping clip";
            continue;
        }

        // Title clips - export parity with TimelineEngine::addClipToGES().
        // Must come before the URI-asset path: a title has no file.
        if (clip.isTitle()) {
            QString titleErr;
            GESAsset *titleAsset = ClipBuilder::titleAsset(&titleErr);
            GESClip *title = titleAsset ? ClipBuilder::addTitle(targetLayer, titleAsset, clip) : nullptr;
            if (!titleAsset)
                qWarning() << "Render: could not request title asset:" << titleErr;
            else if (!title)
                qWarning() << "Render: layer refused title clip on" << clip.trackId;
            else
                ClipEffects::applyToClip(title, ClipBuilder::titleEffects(clip.effects), m_projectDir, glRender, ClipEffects::DisabledEffects::AddInactive);
            continue;
        }

        if (clip.isCut()) {
            if (!CutLayer::addClip(targetLayer, clip)) qWarning() << "Render: layer refused" << clip.clipId;
            continue;
        }

        GESTrackType trackType;
        if (!ClipBuilder::trackTypeOf(clip, &trackType)) continue;

        // Another timeline as one clip, parity with TimelineEngine::addNestedClip().
        if (clip.isNested()) {
            // Its media first: a request may pump the event loop, which the
            // building must not. Always the original files, as below.
            QHash<QString, GESAsset *> assets, requested;
            QString broken;
            glModeGuard.release();
            for (const QString &path : NestedSource::mediaPaths(clip.nestedClips)) {
                gchar *u = gst_filename_to_uri(path.toUtf8().constData(), nullptr);
                GError *e = nullptr;
                GESAsset *a = GES_ASSET(ges_uri_clip_asset_request_sync(u, &e));
                g_free(u);
                if (a) {
                    GESAsset *target = ges_asset_get_proxy_target(a);   // borrowed
                    if (target && ges_asset_get_error(target)) broken = path;
                    requested.insert(path, a);
                    if (!e) assets.insert(path, target ? target : a);
                }
                if (e) g_error_free(e);
            }
            glModeGuard.engage();
            GESClip *added = nullptr;
            if (broken.isEmpty()) {
                NestedSource::Context ctx;
                ctx.width = mixWidth;
                ctx.height = mixHeight;
                ctx.fpsNum = fpsNum;
                ctx.fpsDen = fpsDen;
                ctx.gl = glRender;
                ctx.projectDir = m_projectDir;
                // Only used while the clip is being built, but kept by it: by value.
                ctx.asset = [assets](const QString &path) { return assets.value(path, nullptr); };
                added = NestedSource::addClip(targetLayer, clip, trackType, ctx);
            }
            if (added) {
                ClipEffects::applyToClip(added, clip.effects, m_projectDir, glRender,
                                         ClipEffects::DisabledEffects::AddInactive);
                CutLayer::addTap(added, clip);
                ClipBuilder::applyTrackAudio(added, clip);
            } else if (broken.isEmpty()) {
                qWarning() << "Render: layer refused timeline clip on" << clip.trackId;
            }
            for (GESAsset *a : requested) g_object_unref(a);
            if (!broken.isEmpty()) {
                gst_object_unref(timeline);
                complete(false, QStringLiteral("Original media offline/broken (proxy was installed for preview, "
                                                "cannot render from it): ") + broken);
                return false;
            }
            continue;
        }

        gchar *uri = gst_filename_to_uri(filePath.toUtf8().constData(), nullptr);
        GError *gerr = nullptr;
        // Requesting an asset by the ORIGINAL file's URI transparently
        // follows GES's own proxy chain (ges-asset.c's ASSET_PROXIED
        // lookup loop) and hands back whatever ges_asset_set_proxy()
        // last installed for it - i.e. if a preview proxy (ProxyAssets.h)
        // is currently installed, `requestedAsset` here IS that low-
        // resolution proxy, silently. Render must NEVER export proxy
        // quality - this is the one unwrap standing between that
        // silent-downgrade bug and every export, so do not remove or
        // "simplify" this without re-reading proxy_build_plan.md J.4.5.
        // An uncached asset makes this run a nested main loop (Qt's glib
        // dispatcher included), so the preview must see its own GL mode then.
        glModeGuard.release();
        GESAsset *requestedAsset = GES_ASSET(ges_uri_clip_asset_request_sync(uri, &gerr));
        glModeGuard.engage();
        if (requestedAsset && !gerr) {
            GESAsset *target = ges_asset_get_proxy_target(requestedAsset);
            // transfer-none (borrowed) - do not unref target separately
            // from requestedAsset below.
            GESAsset *renderAsset = target ? target : requestedAsset;
            if (target && ges_asset_get_error(target)) {
                // The REAL original is offline/broken - fail loudly rather
                // than silently rendering the clip from the proxy (or
                // skipping it outright). A render missing a clip, or
                // quietly downgraded to proxy quality, is worse than one
                // that stops with a clear error.
                qWarning() << "Render: proxy installed for" << filePath
                           << "but the original asset has an error - failing the job";
                g_object_unref(requestedAsset);
                g_error_free(gerr);
                g_free(uri);
                gst_object_unref(timeline);
                complete(false, QStringLiteral("Original media offline/broken (proxy was installed for preview, "
                                                "cannot render from it): ") + filePath);
                return false;
            }

            GESClip *addedClip = ClipBuilder::addMedia(targetLayer, renderAsset, clip, trackType);
            // Unref what was actually REQUESTED, not whatever ended up
            // used - get_proxy_target() is transfer-none, so unreffing
            // `target` instead would be a use-after-free on the asset
            // cache's own reference.
            g_object_unref(requestedAsset);

            // Render-path parity with TimelineEngine::addClipToGES() -
            // without this, effects previewed in the live timeline would
            // silently not appear in the exported file.
            if (addedClip) {
                // Same arguments as the preview (TimelineEngine::addClipToGES()):
                // the timeline mode decides GPU vs CPU-wrapped effect chains.
                ClipEffects::applyToClip(addedClip, clip.effects, m_projectDir, glRender,
                                         ClipEffects::DisabledEffects::AddInactive);
                CutLayer::addTap(addedClip, clip);

                // Track volume and pan: the render builds its own GES timeline,
                // so the preview's live track settings are applied here too.
                ClipBuilder::applyTrackAudio(addedClip, clip);
            }
        }
        if (gerr) g_error_free(gerr);
        g_free(uri);
    }

    ClipBuilder::applyTransitions(layers, clips);

    if (!ges_timeline_commit_sync(timeline)) {
        gst_object_unref(timeline);
        complete(false, QStringLiteral("Failed to commit timeline"));
        return false;
    }
    glModeGuard.release();

    // --- encoding profile ---------------------------------------------------
    GstEncodingContainerProfile *containerProfile;
    GstCaps *containerCaps;
    if (format == "MKV") {
        containerCaps = gst_caps_from_string("video/x-matroska");
        containerProfile = gst_encoding_container_profile_new("matroska", "Matroska", containerCaps, nullptr);
    } else if (format == "WEBM") {
        containerCaps = gst_caps_from_string("video/webm");
        containerProfile = gst_encoding_container_profile_new("webm", "WebM", containerCaps, nullptr);
    } else if (format == "MOV") {
        containerCaps = gst_caps_from_string("video/quicktime");
        containerProfile = gst_encoding_container_profile_new("mov", "QuickTime", containerCaps, nullptr);
    } else {
        containerCaps = gst_caps_from_string("video/quicktime,variant=iso");
        containerProfile = gst_encoding_container_profile_new("mp4", "MP4", containerCaps, nullptr);
    }
    gst_caps_unref(containerCaps);

    GstCaps *videoCaps = gst_caps_from_string(codecCaps(codec));
    // Without a profile in the caps NVENC (and others) negotiate whatever
    // their sink caps allow first, which came out as Constrained Baseline.
    // Ask for High - but only when the pinned encoder's src template can
    // actually produce it, so an encoder limited to baseline/main still
    // renders instead of failing caps negotiation.
    if (codec == CodecFamily::H264 && encoderSupportsH264High(encoderElement)) {
        gst_caps_set_simple(videoCaps, "profile", G_TYPE_STRING, "high", nullptr);
    }
    GstCaps *restrictionCaps = gst_caps_from_string("video/x-raw");
    gst_caps_set_simple(restrictionCaps,
                        "format", G_TYPE_STRING, pixelFormat.toUtf8().constData(),
                        "colorimetry", G_TYPE_STRING, "bt709",
                        "interlace-mode", G_TYPE_STRING, "progressive",
                        "width", G_TYPE_INT, width,
                        "height", G_TYPE_INT, height,
                        "framerate", GST_TYPE_FRACTION, fpsNum, fpsDen,
                        nullptr);
    // Square output pixels. Without it encodebin's videoscale is free to
    // pick a PAR that preserves the DAR exactly (3840x1640 -> 1280x546 would
    // not come out as plain 1:1).
    if (needsOutputScale)
        gst_caps_set_simple(restrictionCaps, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, nullptr);

    GstEncodingVideoProfile *videoProfile =
        gst_encoding_video_profile_new(videoCaps, nullptr, restrictionCaps, 0);
    gst_caps_unref(videoCaps);
    gst_caps_unref(restrictionCaps);
    gst_encoding_profile_set_name(GST_ENCODING_PROFILE(videoProfile), "video");
    gst_encoding_video_profile_set_pass(videoProfile, 0);
    // The timeline's own caps already have the output frame rate, so encodebin's
    // videorate has nothing to convert - and at EOS it repeated the last
    // picture: every file was one frame too long. This leaves it out.
    gst_encoding_video_profile_set_variableframerate(videoProfile, TRUE);

    // Pins the exact encoder factory for THIS job. encodebin skips every
    // candidate factory whose name differs from the profile's preset-name, so
    // the choice is job-local - no process-global plugin-rank shuffling, which
    // is what makes two concurrent renders on different backends safe.
    gst_encoding_profile_set_preset_name(GST_ENCODING_PROFILE(videoProfile),
                                         encoderElement.toUtf8().constData());

    if (bitrateMbps > 0) {
        const int bitrateKbps = bitrateMbps * 1000;
        const QString kbpsStr = QString::number(bitrateKbps);
        GstStructure *props = gst_structure_new_empty("application/x-gst-external-properties");

        // Bitrate property name AND UNIT differ per encoder:
        //   x264enc/x265enc/nv*/va*  -> "bitrate",        kbit/s
        //   av1enc/svtav1enc         -> "target-bitrate", kbit/s
        //   vp9enc                   -> "target-bitrate", BIT/s
        if (encoderElement == "vp9enc") {
            setEncoderProp(props, encoderElement, "target-bitrate",
                           QString::number(qint64(bitrateKbps) * 1000));
        } else if (encoderElement == "av1enc" || encoderElement == "svtav1enc") {
            setEncoderProp(props, encoderElement, "target-bitrate", kbpsStr);
        } else {
            setEncoderProp(props, encoderElement, "bitrate", kbpsStr);
        }

        if (backend == "nvidia") {
            setEncoderProp(props, encoderElement, "rc-mode", "vbr");
            setEncoderProp(props, encoderElement, "gop-size", "60");
            setEncoderProp(props, encoderElement, "max-bitrate", kbpsStr);
            applyQualityProps(props, encoderElement, codec, qualityId);
        } else if (backend == "vaapi") {
            setEncoderProp(props, encoderElement, "rate-control", "vbr");
            // VA VBR interprets "bitrate" as the MAXIMUM and targets
            // target-percentage of it; without this it aims at 66%.
            setEncoderProp(props, encoderElement, "target-percentage", "95");
            setEncoderProp(props, encoderElement, "key-int-max", "60");
            applyQualityProps(props, encoderElement, codec, qualityId);
        } else {
            // --- software encoders ------------------------------------------
            // Measured on this machine (22 logical cores, 4K HEVC source):
            // x264enc with its DEFAULT threads=0 ("automatic") already runs
            // the whole process at 1400-1900% CPU, i.e. it is already
            // parallel. x264's own auto value (1.5x cores of frame threads)
            // is better than anything we'd hand it, so x264enc/x265enc are
            // deliberately left alone here.
            // vp9enc is the one that is NOT parallel by default: threads=8,
            // row-mt=false. av1enc/svtav1enc default to auto but not row-mt.
            const int cores = qMax(1, QThread::idealThreadCount());
            // vp9enc calls the GOP length "keyframe-max-dist" (key-int-max
            // does not exist there and used to be silently skipped).
            setEncoderProp(props, encoderElement,
                           encoderElement == "vp9enc" ? "keyframe-max-dist" : "key-int-max", "60");
            applyQualityProps(props, encoderElement, codec, qualityId);   // x264/x265 speed-preset, vp9 cpu-used
            if (codec != CodecFamily::H264 && codec != CodecFamily::H265) {
                setEncoderProp(props, encoderElement, "threads", QString::number(cores));
                setEncoderProp(props, encoderElement, "logical-processors", "0"); // svtav1: auto
                setEncoderProp(props, encoderElement, "row-mt", "true");
                if (encoderElement != "vp9enc")
                    setEncoderProp(props, encoderElement, "cpu-used", "4");
            }
        }
        // NVENC AV1: pin the tier the encoder will really produce (see
        // probeAv1Tier). Software/VA AV1 encoders are not probed.
        if (codec == CodecFamily::AV1 && backend == "nvidia"
                && encoderElement.contains(QLatin1String("av1enc"))) {
            QElapsedTimer probeTimer; probeTimer.start();
            const QString tier = probeAv1Tier(encoderElement, props, pixelFormat,
                                              width, height, fpsNum, fpsDen);
            qDebug() << "Render: AV1 tier probe ->" << (tier.isEmpty() ? "none" : tier)
                     << "in" << probeTimer.elapsed() << "ms";
            if (!tier.isEmpty()) {
                GstCaps *pinned = gst_caps_from_string(codecCaps(codec));
                gst_caps_set_simple(pinned, "tier", G_TYPE_STRING, tier.toUtf8().constData(), nullptr);
                gst_encoding_profile_set_format(GST_ENCODING_PROFILE(videoProfile), pinned);
                gst_caps_unref(pinned);
            }
        }
        gst_encoding_profile_set_element_properties(GST_ENCODING_PROFILE(videoProfile), props);
    }

    gst_encoding_container_profile_add_profile(containerProfile, GST_ENCODING_PROFILE(videoProfile));

    GstCaps *audioCaps;
    if (format == "MKV" || format == "WEBM") audioCaps = gst_caps_from_string("audio/x-opus");
    else audioCaps = gst_caps_from_string("audio/mpeg,mpegversion=4,stream-format=raw");
    GstEncodingAudioProfile *audioProfile = gst_encoding_audio_profile_new(audioCaps, nullptr, nullptr, 0);
    gst_caps_unref(audioCaps);
    gst_encoding_profile_set_name(GST_ENCODING_PROFILE(audioProfile), "audio");
    gst_encoding_container_profile_add_profile(containerProfile, GST_ENCODING_PROFILE(audioProfile));

    // --- pipeline -----------------------------------------------------------
    // Burnt-in subtitles ({look, lines: [{s, e, text}]}, timeline seconds), at the mixing size like the preview.
    GstElement *subtitles = nullptr;
    if (const QVariantMap sub = m_settings.value("subtitles").toMap(); !sub.isEmpty()) {
        QVector<SubtitleLine> lines;
        for (const QVariant &v : sub.value("lines").toList()) {
            const QVariantMap l = v.toMap();
            lines.append({l.value("s").toDouble(), l.value("e").toDouble(), l.value("text").toString()});
        }
        subtitles = static_cast<GstElement *>(SubtitlePainter::makeElement(QSize(mixWidth, mixHeight), SubtitleLook::fromMap(sub.value("look").toMap()), lines, glRender));
        if (!subtitles) {
            gst_object_unref(timeline);
            complete(false, QStringLiteral("The subtitles cannot be burnt in: GStreamer's overlaycomposition or gloverlaycompositor is missing."));
            return false;
        }
        qDebug() << "Render job" << m_id << "burns in" << lines.size() << "subtitles";
    }
    Front front{nullptr, subtitles};
    if (const QString tg = m_settings.value("timelineGrade").toString(); !ClipEffects::timelineGraph(tg, m_projectDir).isEmpty()) {
        front[0] = ClipEffects::makeTimelineGrade(tg, m_projectDir, glRender);
        if (!front[0]) {
            dropFront(front);
            gst_object_unref(timeline);
            complete(false, QStringLiteral("The grade of the timeline cannot be rendered: its element is missing."));
            return false;
        }
        qDebug() << "Render job" << m_id << "has a grade on the whole timeline";
    }
    m_pipeline = (GstElement*)ges_pipeline_new();
    ++GlWorkload::renderPipelines();
    if (glRender) {
        GlDisplay::giveOwn(m_pipeline);
        // Must be in place before the tracks get linked (set_timeline /
        // set_mode below); the pipeline keeps its own ref.
        if (!g_object_class_find_property(G_OBJECT_GET_CLASS(m_pipeline), "render-video-filter")) {
            destroyPipeline();
            gst_object_unref(timeline);
            dropFront(front);
            complete(false, QStringLiteral("GL render: the loaded GES lacks the render-video-filter patch "
                                           "(patches/ges-gl-mode.patch)"));
            return false;
        }
        // 8-bit 4:2:0 (or 4:4:4) from the RGBA8 canvas; anything else the
        // encoder wants (10-bit) is left to encodebin's videoconvert.
        const QString glFormat = (pixelFormat == QLatin1String("I420") || pixelFormat == QLatin1String("NV12")
                                  || pixelFormat == QLatin1String("Y444")) ? pixelFormat : QStringLiteral("NV12");
        QString filterError;
        GstElement *filter = makeGlRenderFilter(glFormat, front, &filterError);
        if (!filter) {
            destroyPipeline();
            gst_object_unref(timeline);
            complete(false, QStringLiteral("GL render: cannot build the GL output converter: ") + filterError);
            return false;
        }
        installRenderTap(filter, fpsNum, fpsDen);
        g_object_set(m_pipeline, "render-video-filter", filter, nullptr);   // sinks the floating ref
        qDebug() << "Render job" << m_id << "GL output conversion: RGBA ->" << glFormat << "bt709";
    } else if (g_object_class_find_property(G_OBJECT_GET_CLASS(m_pipeline), "render-video-filter")) {
        if (GstElement *filter = makeCpuRenderFilter(pixelFormat, front)) {
            installRenderTap(filter, fpsNum, fpsDen);
            g_object_set(m_pipeline, "render-video-filter", filter, nullptr);   // sinks the floating ref
            qDebug() << "Render job" << m_id << "CPU output conversion: RGBA ->" << pixelFormat << "bt709";
        }
    }
    // Connected this early so a scaler created while the render settings /
    // timeline are attached is caught too; installOutputScalerTuner() below
    // sweeps whatever already exists.
    if (needsOutputScale)
        g_signal_connect(m_pipeline, "deep-element-added", G_CALLBACK(onDeepElementAdded), nullptr);
    ges_pipeline_set_timeline(GES_PIPELINE(m_pipeline), timeline);

    gchar *outputUri = gst_filename_to_uri(m_outputPath.toUtf8().constData(), nullptr);
    gboolean ok = ges_pipeline_set_render_settings(GES_PIPELINE(m_pipeline), outputUri,
                                                   GST_ENCODING_PROFILE(containerProfile));
    gst_encoding_profile_unref(GST_ENCODING_PROFILE(containerProfile));
    g_free(outputUri);

    if (!ok) {
        destroyPipeline();
        complete(false, QStringLiteral("Failed to configure render settings."));
        return false;
    }

    ges_pipeline_set_mode(GES_PIPELINE(m_pipeline), GES_PIPELINE_MODE_RENDER);

    // encodebin builds its own videoconvert ! videoscale ! videoconvert chain
    // (method=4-tap, add-borders=TRUE, not configurable through the profile)
    // when the track is linked. Retune that videoscale when the output size
    // differs from the mixing size; otherwise the pipeline is left exactly as
    // it was (the scaler stays in passthrough).
    if (needsOutputScale)
        installOutputScalerTuner(m_pipeline);

    GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(m_pipeline));
    gst_bus_add_watch(bus, busCallback, this);
    gst_object_unref(bus);

    if (rangeEnd > 0.0 && !installRangeSeek(timeline)) {
        destroyPipeline();
        complete(false, QStringLiteral("Failed to prepare the render range."));
        return false;
    }

    if (gst_element_set_state(m_pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        destroyPipeline();
        complete(false, QStringLiteral("Failed to start render pipeline state."));
        return false;
    }

    m_state = Running;
    m_timer->start();
    emit started(m_id);
    qDebug() << "Render job" << m_id << "started ->" << m_outputPath;
    return true;
}

// ---- Rendering a part of the timeline --------------------------------------
// The WHOLE timeline is built and seeked to the start of the range, as the
// preview does it: transitions, fades and keyframes at the edges are the same
// as in a full render, and nothing before the range is decoded. The first
// buffer of each track is held back until the flushing seek replaced it, so
// the encoder and the muxer see the range only.
struct RangeSeek {
    struct Track {
        GstPad *pad = nullptr;          // own ref
        std::atomic<bool> held{false};
        std::atomic<bool> flushed{false};
    };
    std::vector<std::unique_ptr<Track>> tracks;
    std::atomic<int> waiting{0};
    QPointer<RenderJob> job;
    ~RangeSeek() { for (auto &t : tracks) if (t->pad) gst_object_unref(t->pad); }
};

namespace {
struct RangeProbe { std::shared_ptr<RangeSeek> seek; RangeSeek::Track *track; };

GstPadProbeReturn rangeHoldProbe(GstPad *, GstPadProbeInfo *, gpointer data)
{
    auto *p = static_cast<RangeProbe *>(data);
    if (p->track->flushed) return GST_PAD_PROBE_REMOVE;
    if (!p->track->held.exchange(true) && --p->seek->waiting == 0) {
        // the seek goes out from the main thread, not from a streaming thread
        std::shared_ptr<RangeSeek> seek = p->seek;
        QMetaObject::invokeMethod(qApp, [seek]() {
            if (seek->job) QMetaObject::invokeMethod(seek->job.data(), "sendRangeSeek");
        }, Qt::QueuedConnection);
    }
    return GST_PAD_PROBE_OK;            // blocked until the flush
}

GstPadProbeReturn rangeFlushProbe(GstPad *, GstPadProbeInfo *info, gpointer data)
{
    auto *p = static_cast<RangeProbe *>(data);
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(ev) == GST_EVENT_FLUSH_STOP && p->track->held) {
        p->track->flushed = true;
        return GST_PAD_PROBE_REMOVE;
    }
    return GST_PAD_PROBE_OK;
}

void rangeProbeFree(gpointer data) { delete static_cast<RangeProbe *>(data); }
} // namespace

bool RenderJob::installRangeSeek(void *gesTimeline)
{
    GESTimeline *timeline = GES_TIMELINE(gesTimeline);
    auto seek = std::make_shared<RangeSeek>();
    seek->job = this;
    GList *tracks = ges_timeline_get_tracks(timeline);
    for (GList *t = tracks; t; t = t->next) {
        GstPad *pad = ges_timeline_get_pad_for_track(timeline, GES_TRACK(t->data));   // transfer none
        if (!pad) continue;
        auto tr = std::make_unique<RangeSeek::Track>();
        tr->pad = GST_PAD(gst_object_ref(pad));
        seek->tracks.push_back(std::move(tr));
    }
    g_list_free_full(tracks, gst_object_unref);
    if (seek->tracks.empty()) return false;
    seek->waiting = int(seek->tracks.size());
    for (auto &t : seek->tracks) {
        gst_pad_add_probe(t->pad, GstPadProbeType(GST_PAD_PROBE_TYPE_BLOCK | GST_PAD_PROBE_TYPE_BUFFER),
                          rangeHoldProbe, new RangeProbe{seek, t.get()}, rangeProbeFree);
        gst_pad_add_probe(t->pad, GST_PAD_PROBE_TYPE_EVENT_FLUSH,
                          rangeFlushProbe, new RangeProbe{seek, t.get()}, rangeProbeFree);
    }
    m_rangeSeek = seek;
    return true;
}

void RenderJob::sendRangeSeek()
{
    if (!m_pipeline || !m_rangeSeek || m_state != Running) return;
    const GstClockTime from = TimeConv::secToNs(rangeStart), to = TimeConv::secToNs(rangeEnd);
    qDebug() << "Render job" << m_id << "range" << rangeStart << "-" << rangeEnd << "s";
    for (auto &t : m_rangeSeek->tracks) {
        GstEvent *ev = gst_event_new_seek(1.0, GST_FORMAT_TIME,
                                          GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                          GST_SEEK_TYPE_SET, gint64(from), GST_SEEK_TYPE_SET, gint64(to));
        if (!gst_pad_send_event(t->pad, ev)) {
            complete(false, QStringLiteral("Cannot seek to the start of the range."));
            return;
        }
    }
}

void RenderJob::cancel()
{
    if (m_state != Running && m_state != Queued) return;
    destroyPipeline();
    m_state = Cancelled;
    emit finished(m_id, false, 0, QStringLiteral("Cancelled"));
}

void RenderJob::destroyPipeline()
{
    if (m_timer) m_timer->stop();
    if (m_pipeline) {
        // Removing the watch before NULL-ing avoids a bus callback firing into
        // a half-torn-down job.
        GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(m_pipeline));
        if (bus) {
            gst_bus_remove_watch(bus);
            gst_object_unref(bus);
        }
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        gst_object_unref(m_pipeline);
        m_pipeline = nullptr;
        m_rangeSeek.reset();
        --GlWorkload::renderPipelines();
    }
}

void RenderJob::complete(bool success, const QString &errorMessage)
{
    if (m_state == Finished || m_state == Failed || m_state == Cancelled) return;

    qint64 fileSize = 0;
    if (success) {
        QFileInfo fi(m_outputPath);
        if (fi.exists()) fileSize = fi.size();
        if (m_progress < 100) {
            m_progress = 100;
            emit progressChanged(m_id, 100);
        }
    }
    destroyPipeline();
    QString why = errorMessage;
    // the subtitles as a file of their own, beside the finished video
    if (const QVariantMap f = m_settings.value("subtitleFile").toMap(); success && !f.isEmpty()) {
        QList<SpeechLine> lines;
        for (const QVariant &v : f.value("lines").toList()) {
            const QVariantMap l = v.toMap();
            lines << SpeechLine{l.value("s").toDouble(), l.value("e").toDouble(), l.value("text").toString(), false};
        }
        QSaveFile out(f.value("path").toString());
        const QByteArray b = SpeechLines::toSrt(lines);
        if (!out.open(QIODevice::WriteOnly) || out.write(b) != b.size() || !out.commit()) {
            success = false;
            why = QStringLiteral("The video is ready, but its subtitles could not be written: ") + out.errorString();
        }
    }
    m_state = success ? Finished : Failed;
    emit finished(m_id, success, fileSize, why);
}

void RenderJob::tick()
{
    if (!m_pipeline || m_state != Running) return;

    gint64 position = 0;
    if (!gst_element_query_position(m_pipeline, GST_FORMAT_TIME, &position)) return;

    const double positionSec = qMax(0.0, (double)position / GST_SECOND - rangeStart);
    const qint64 currentTime = QDateTime::currentMSecsSinceEpoch();
    const double timeDiffSec = (currentTime - m_lastRealTime) / 1000.0;

    if (timeDiffSec > 0.4) {
        const double videoDiffSec = positionSec - m_lastPositionSec;
        const double currentFps = (videoDiffSec / timeDiffSec) * m_targetFps;
        const double totalElapsedSec = (currentTime - m_renderStartTime) / 1000.0;
        const double avgFps = (totalElapsedSec > 0) ? (positionSec / totalElapsedSec) * m_targetFps : 0.0;
        if (currentFps > 0) emit fpsChanged(m_id, currentFps, avgFps);
        m_lastRealTime = currentTime;
        m_lastPositionSec = positionSec;
    }

    if (totalDuration > 0) {
        const int newProgress = std::min(100, (int)((positionSec / totalDuration) * 100.0));
        if (newProgress != m_progress) {
            m_progress = newProgress;
            emit progressChanged(m_id, m_progress);
        }
    }
}

gboolean RenderJob::busCallback(GstBus *bus, GstMessage *msg, gpointer data)
{
    Q_UNUSED(bus);
    RenderJob *job = static_cast<RenderJob*>(data);

    switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_STATE_CHANGED:
        if (GST_MESSAGE_SRC(msg) == GST_OBJECT(job->m_pipeline) && !job->m_convertersLogged) {
            GstState oldS, newS;
            gst_message_parse_state_changed(msg, &oldS, &newS, nullptr);
            if (newS == GST_STATE_PLAYING) {
                job->m_convertersLogged = true;
                logEncodebinConverters(job->m_pipeline);
            }
        }
        break;
    case GST_MESSAGE_EOS:
        qDebug() << "Render job" << job->m_id << "finished (EOS)";
        job->complete(true, QString());
        break;
    case GST_MESSAGE_ERROR: {
        GError *err = nullptr;
        gchar *debug = nullptr;
        gst_message_parse_error(msg, &err, &debug);
        const QString errorMsg = QString::fromUtf8(err->message);
        qCritical() << "Render job" << job->m_id << "error:" << errorMsg
                    << "|" << (debug ? debug : "");
        if (debug) g_free(debug);
        g_error_free(err);
        job->complete(false, job->m_glRender ? QStringLiteral("GL render: ") + errorMsg : errorMsg);
        break;
    }
    default:
        break;
    }
    return TRUE;
}

// ===========================================================================
// RenderEngine
// ===========================================================================

RenderEngine::RenderEngine(QObject *parent)
    : QObject(parent)
{
    gst_init(nullptr, nullptr);
    ges_init();
    normaliseEncoderRanks();
}

RenderEngine::~RenderEngine()
{
    for (RenderJob *job : m_jobs) {
        job->cancel();
        delete job;
    }
    m_jobs.clear();
}

bool RenderEngine::isRendering() const { return activeJobCount() > 0; }

int RenderEngine::activeJobCount() const
{
    int n = 0;
    for (const RenderJob *j : m_jobs) if (j->state() == RenderJob::Running) ++n;
    return n;
}

int RenderEngine::queuedJobCount() const
{
    int n = 0;
    for (const RenderJob *j : m_jobs) if (j->state() == RenderJob::Queued) ++n;
    return n;
}

QVariantMap RenderEngine::qualityOptions(const QString &backend, const QString &codec) const
{
    QVariantMap out;
    const QString enc = selectEncoderElement(backend, parseCodec(codec), nullptr);
    const QualityFamily fam = qualityFamilyFor(enc);
    QVariantList list;
    QString defaultId;
    for (const QualityOption &o : qualityOptionsFor(fam)) {
        QVariantMap m;
        m["id"] = QString::fromLatin1(o.id);
        m["label"] = QString::fromUtf8(o.label);
        m["shortLabel"] = QString::fromUtf8(o.shortLabel);
        m["description"] = QString::fromUtf8(o.description);
        m["isDefault"] = o.isDefault;
        if (o.isDefault) defaultId = QString::fromLatin1(o.id);
        list.append(m);
    }
    out["family"] = qualityFamilyKey(fam);
    out["encoder"] = enc;
    out["options"] = list;
    out["defaultId"] = defaultId;
    return out;
}

bool RenderEngine::outputPathExists(const QString &outputPath) const
{
    return QFileInfo::exists(outputPath);
}

int RenderEngine::startRender(const QString &outputPath,
                              const QVariantList &clipList,
                              double totalDuration,
                              const QVariantMap &settings)
{
    Q_UNUSED(totalDuration);

    // the canvas as the job counts it: the project's, else the output size
    double w = settings.value("canvasWidth", 0).toDouble(), h = settings.value("canvasHeight", 0).toDouble();
    if (!(w > 0 && h > 0)) {
        const QStringList dim = settings.value("resolution").toString().split(' ').first().split('x');
        w = dim.first().toDouble();
        h = dim.last().toDouble();
    }
    const QList<RenderJob::Clip> clips = ClipBuilder::fromList(ObjectLinks::resolved(clipList, w > 0 ? w : 1920, h > 0 ? h : 1080, settings.value("projectDir").toString()));
    double calculatedDuration = 0.0;
    for (const RenderJob::Clip &clip : clips)
        calculatedDuration = qMax(calculatedDuration, clip.startTime + clip.durationSeconds);

    if (clips.isEmpty()) { emit error("No clips to render"); return -1; }
    // An export must not differ from what the timeline will sound like in a minute.
    if (const QStringList wait = CleanVoice::missing(clipList, settings.value("projectDir").toString()); !wait.isEmpty()) {
        emit error(QStringLiteral("Clean Voice has not finished with the sound of %1. Wait for it, or switch the effect off.")
                       .arg(QFileInfo(wait.first()).fileName() + (wait.size() > 1 ? QStringLiteral(" and %1 more").arg(wait.size() - 1) : QString())));
        return -1;
    }
    if (calculatedDuration <= 0.0) { emit error("Total duration is zero"); return -1; }
    const double rangeStart = qMax(0.0, settings.value("rangeStart", 0.0).toDouble());
    const double rangeEnd = qMin(calculatedDuration, settings.value("rangeEnd", 0.0).toDouble());
    const bool ranged = settings.value("rangeEnd", 0.0).toDouble() > 0.0;
    if (ranged && rangeEnd <= rangeStart) { emit error("The render range is empty"); return -1; }

    RenderJob *job = new RenderJob(m_nextJobId++, outputPath, settings, this);
    job->clips = clips;
    job->totalDuration = calculatedDuration;
    if (ranged && (rangeStart > 0.0 || rangeEnd < calculatedDuration)) {
        job->rangeStart = rangeStart;
        job->rangeEnd = rangeEnd;
        job->totalDuration = rangeEnd - rangeStart;
    }

    connect(job, &RenderJob::started, this, &RenderEngine::jobStarted);
    connect(job, &RenderJob::progressChanged, this, &RenderEngine::jobProgress);
    connect(job, &RenderJob::fpsChanged, this, &RenderEngine::jobFps);
    connect(job, &RenderJob::finished, this, &RenderEngine::onJobFinished);

    m_jobs.append(job);

    const bool canStartNow = !conflicts(job) && activeJobCount() < m_maxParallel;
    emit jobEnqueued(job->id(), canStartNow, canStartNow ? 0 : queuedJobCount());

    pumpQueue();
    emit renderingChanged();
    return job->id();
}

// A queued job may not start while another RUNNING job would collide with it:
//  - same output file  -> two pipelines writing one file = real corruption
//  - same backend      -> both want the same encoder hardware; GES/encodebin
//                         handles this, but it only makes both slower, and for
//                         "cpu" it would oversubscribe every core twice over
bool RenderEngine::conflicts(const RenderJob *candidate) const
{
    for (const RenderJob *j : m_jobs) {
        if (j == candidate || j->state() != RenderJob::Running) continue;
        if (j->outputPath() == candidate->outputPath()) return true;
        if (j->backendKey() == candidate->backendKey()) return true;
    }
    return false;
}

void RenderEngine::pumpQueue()
{
    // Reentrancy guard: RenderJob::start() can fail synchronously, which emits
    // finished() -> onJobFinished() -> pumpQueue() again while we are still
    // inside this loop (and while m_jobs is being mutated by the reaper).
    if (m_pumping) return;
    m_pumping = true;

    // FIFO: walk jobs in submission order, start the first non-conflicting
    // queued one, until nothing more can start.
    bool progressed = true;
    while (progressed) {
        progressed = false;
        if (activeJobCount() >= m_maxParallel) break;
        const QList<RenderJob*> snapshot = m_jobs;
        for (RenderJob *job : snapshot) {
            if (!m_jobs.contains(job)) continue;
            if (job->state() != RenderJob::Queued) continue;
            if (conflicts(job)) continue;
            job->start();   // emits finished() synchronously on failure
            progressed = true;
            break;
        }
    }
    m_pumping = false;
}

void RenderEngine::onJobFinished(int jobId, bool success, qint64 fileSize, const QString &errorMessage)
{
    emit jobFinished(jobId, success, fileSize, errorMessage);

    // Reap terminal jobs so the list stays bounded, then start whatever the
    // freed-up backend now allows.
    for (int i = m_jobs.size() - 1; i >= 0; --i) {
        RenderJob *j = m_jobs.at(i);
        if (j->state() == RenderJob::Queued || j->state() == RenderJob::Running) continue;
        m_jobs.removeAt(i);
        j->deleteLater();
    }

    pumpQueue();
    emit renderingChanged();
}

void RenderEngine::cancelJob(int jobId)
{
    for (RenderJob *j : m_jobs) {
        if (j->id() == jobId) { j->cancel(); return; }
    }
}

void RenderEngine::cancelRender()
{
    const QList<RenderJob*> snapshot = m_jobs;
    for (RenderJob *j : snapshot) j->cancel();
}
