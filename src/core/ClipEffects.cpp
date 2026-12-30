#include "ClipEffects.h"
#include "TrackBetween.h"
#include "TimeConv.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHash>
#include <QSet>
#include <QVector>
#include <QDebug>
#include <cmath>
#include "ClipBuilder.h"
#include <gst/controller/gstinterpolationcontrolsource.h>
#include <gst/video/video.h>
#include <gst/pbutils/pbutils.h>

namespace ClipEffects {

namespace {

struct RegistryEntry {
    // Passed verbatim to ges_effect_new(). The element whose properties
    // the "params" JSON object addresses MUST be named "effect0" in here
    // (ges_timeline_element_lookup_child() searches all child elements by
    // unqualified property name, which is ambiguous only if two elements
    // in the same bin share a property name - none of the v1 chains do,
    // so no further qualification has been needed).
    const char *binDescription;
    // Same effect as a GPU-native chain for GL timeline mode (frames in
    // GLMemory in and out, no up/download bracket). nullptr = no GPU
    // implementation: GL mode then wraps binDescription in
    // gldownload ! ... ! glupload (or leaves it alone for audio effects).
    const char *glBinDescription = nullptr;
    bool audio = false;
    // GL mode uses glBinDescription by default. false = opt-in only
    // (GCS_GPU_EFFECTS=+type), for a GPU port still being validated.
    bool gpuDefault = true;
    // Optional per-instance check whether glBinDescription can express
    // these params (nullptr = always). false -> wrapped CPU chain; `why`
    // is logged once per type.
    bool (*glEligible)(const QJsonObject &params, const QString &projectDir, QString *why) = nullptr;
    // Optional: called right after ges_effect_new() when (and only when) the
    // GPU chain was built, before the effect is added to the clip - for
    // per-clip configuration the GL element cannot find out itself.
    void (*glSetup)(GESClip *clip, GESEffect *effect) = nullptr;
};

// Declared here, defined below setChildPropertyFromVariant() (needs it).
void setSourceColorimetry(GESClip *clip, GESEffect *effect);

const QHash<QString, RegistryEntry> &registry()
{
    static const QHash<QString, RegistryEntry> table = {
        // GL mode: "gccbalance"/"gccgamma" (src/core/gl/gstglbalance.c,
        // gstglgamma.c) reproduce the CPU elements on the GPU. They are told
        // the clip's own colorimetry (glSetup) because the CPU elements work
        // on the decoder's raw Y/Cb/Cr codes. Same property names/ranges,
        // so saved projects and keyframes carry over unchanged. Default ON (user decision 2026-12-12; verified on NVIDIA + Intel,
        // AMD untested). Kill switch: GCS_GPU_EFFECTS=-colorbalance,-gamma.
        { "colorbalance", { "videobalance name=effect0",
                            "glcolorconvert ! gccbalance name=effect0 ! glcolorconvert",
                            false, /*gpuDefault*/ true, nullptr, setSourceColorimetry } },
        { "gamma",        { "gamma name=effect0",
                            "glcolorconvert ! gccgamma name=effect0 ! glcolorconvert",
                            false, /*gpuDefault*/ true, nullptr, setSourceColorimetry } },
        // GPU 3D LUT - see src/core/gl/gstgllut3d.c for the "gcclut3d"
        // element itself. glupload/gldownload bracket it so the chain
        // accepts/returns ordinary system-memory buffers like every other
        // GES effect - GES itself has no idea this one happens to run on
        // the GPU in between.
        { "lut3d",        { "glupload ! glcolorconvert ! gcclut3d name=effect0 ! glcolorconvert ! gldownload",
                            "glcolorconvert ! gcclut3d name=effect0 ! glcolorconvert" } },
        // Tonal curves (Photoshop/Lightroom-style), GPU, via our own
        // "gcccurves" GstGLFilter (src/core/gl/gstglcurves.c) - same
        // glupload/glcolorconvert/gldownload bracketing as lut3d above.
        // Evaluated over a 3D-LUT-file-based approach for this specific
        // effect: a per-channel 1D curve is only 256*3 meaningful
        // numbers, and a .cube file dense enough to look smooth (64+)
        // takes tens-to-hundreds of ms to reparse per mouse-move during
        // a live curve drag - this element instead keeps the curve as a
        // compact control-point STRING and builds its 256x1 lookup
        // texture directly in memory, no file I/O at all. The "curve-
        // points" param is addressed 1:1 (same convention as every
        // other registry entry here) - see gstglcurves.c's property doc
        // for its exact format.
        { "curves",       { "glupload ! glcolorconvert ! gcccurves name=effect0 ! glcolorconvert ! gldownload",
                            "glcolorconvert ! gcccurves name=effect0 ! glcolorconvert" } },
        // Colour-grade "corrector" node (Colour tab; a grade's nodes reach
        // applyToClip() as ordinary entries via flatten()). GPU:
        // "gccgrade" (src/core/gl/gstglgrade.c); CPU: its twin "gcsgrade"
        // (src/core/cpu/gstcsgrade.c) - same properties and maths
        // (src/core/gl/gstgradecommon.h), so CPU mode and a non-GL export
        // never touch the GPU for a corrector node. Kill switch:
        // GCS_GPU_EFFECTS=-corrector.
        { "corrector",    { "videoconvert ! video/x-raw,format=RGBA ! gcsgrade name=effect0 ! videoconvert",
                            "glcolorconvert ! gccgrade name=effect0 ! glcolorconvert" } },
        // A clip's whole colour grade (Colour tab): flatten() turns the grade
        // entry into ONE "gradegraph" effect whose "graph" param is the node
        // graph as compact JSON (gradeGraphJson()). GPU: "gccgradegraph"
        // (src/core/gl/gstglgradegraph.c); CPU: its twin "gcsgradegraph"
        // (src/core/cpu/gstcsgradegraph.c) - same graph code
        // (src/core/gl/gstgradegraphcommon.h), LUT nodes included, so CPU
        // mode and a non-GL export never touch the GPU for a grade. The
        // "corrector" entry above is no longer used by flatten() (kept for
        // GCS_GPU_EFFECTS compatibility and the equivalence tests). Kill
        // switch: GCS_GPU_EFFECTS=-gradegraph.
        // One effect of the Effects tab that a colour node can have too
        // (isNodeEffect()): the same element with a graph of one node.
        { "fxgraph",      { "videoconvert ! video/x-raw,format=RGBA ! gcsgradegraph name=effect0 ! videoconvert",
                            "glcolorconvert ! gccgradegraph name=effect0 ! glcolorconvert" } },
        { "gradegraph",   { "videoconvert ! video/x-raw,format=RGBA ! gcsgradegraph name=effect0 ! videoconvert",
                            "glcolorconvert ! gccgradegraph name=effect0 ! glcolorconvert" } },
        // GL mode: "gccoverlay" (src/core/gl/gstgloverlay.c) is a GPU port of
        // gdkpixbufoverlay (same decoder, properties and blend arithmetic;
        // bit-identical to the CPU element on RGBA frames, measured with
        // tests/gpu_equiv). The overlayImageUsable() guard below applies to
        // both paths. Kill switch: GCS_GPU_EFFECTS=-imageoverlay.
        { "imageoverlay", { "gdkpixbufoverlay name=effect0",
                            "glcolorconvert ! gccoverlay name=effect0 ! glcolorconvert",
                            false, /*gpuDefault*/ true } },
        // Chroma/color key - the REAL frei0r "select0r" filter (Kdenlive's
        // "Chroma Key: Advanced (Colour Selection)"), via gst-plugins-bad's
        // frei0r wrapper (libgstfrei0r.so, part of gstreamer1.0-plugins-bad,
        // already a dependency) dynamically loading the actual frei0r
        // select0r.so plugin at runtime from the frei0r-plugins system
        // package (a REQUIRED runtime dependency - see CMakeLists.txt's
        // CPACK_DEBIAN_PACKAGE_DEPENDS and TODO.txt; without it installed,
        // "frei0r-filter-select0r" simply doesn't exist as a GStreamer
        // element and ges_effect_new() below fails outright). This
        // replaced an earlier glalpha-based approximation once this
        // element was found to exist and actually be installable - no
        // more parameter translation/approximation needed anywhere, the
        // property names and semantics are 1:1 with what Kdenlive's own
        // UI exposes (confirmed via `gst-inspect-1.0 frei0r-filter-select0r`
        // against the real property set: color-to-select-r/g/b,
        // delta-r---a---hue, delta-g---b---chroma, delta-b---i---i,
        // edge-mode, invert-selection, operation, selection-subspace,
        // slope, subspace-shape - all plain double/float/bool, no enums,
        // so setChildPropertyFromVariant() below needs no changes either).
        // select0r is a plain CPU GstVideoFilter requiring RGBA buffers
        // (not GL textures), hence videoconvert brackets instead of
        // glupload/gldownload.
        //
        // frei0r-filter-alpha0ps after it: select0r's alpha output is
        // strictly BINARY (measured: 2 distinct alpha values across a
        // real anti-aliased glyph edge, zero partial-coverage pixels) -
        // an anti-aliased source's edge ramp (e.g. a title's glyph
        // edges, luma 42/67/130/188/217 between background and
        // foreground) stays fully OPAQUE at every one of those ramp
        // pixels as long as it's outside the keyed color's threshold
        // radius, which is exactly what reads as a thin dark fringe
        // around the kept content. alpha0ps's "Shrink hard" (operation=
        // 2/7=0.2857, the plugin's own enum-as-float encoding, same
        // pattern as select0r's) erodes the opaque alpha region by
        // shrink-grow-blur-amount, measured at ~1 source pixel per 0.05
        // (quantized - 0.05 and 0.15 measured identical, so 0.05 is the
        // safe minimum step) - eats exactly the fringe ring and nothing
        // more (measured: ~15% of the kept pixel count at 0.05, vs. the
        // glyphs visibly eroding away by 0.7). Runs at the effect's
        // NATIVE resolution (GES's own capsfilter pins the bin to the
        // clip's source caps before this chain), so a 1-source-pixel
        // erosion stays proportionate regardless of project resolution -
        // no scale-dependent parameter needed. Also from frei0r-plugins,
        // not a new dependency.
        { "colorkey",     { "videoconvert ! video/x-raw,format=RGBA ! frei0r-filter-select0r name=effect0"
                             " ! frei0r-filter-alpha0ps name=___ges__gcc_alpha0ps operation=0.2857 shrink-grow-blur-amount=0.05 ! videoconvert",
                            "glcolorconvert ! gccchroma name=effect0 ! glcolorconvert" } },
        // The alpha0ps element is named with GES's "___ges__" prefix so GES
        // does not expose its properties: alpha0ps also has an "operation"
        // property, and (first name match wins) it used to shadow select0r's
        // "operation", so the importer/preset value never reached select0r
        // and the fringe erosion never ran. GPU path: "gccchroma"
        // (src/core/gl/gstglchroma.c) ports select0r plus this alpha0ps
        // "shrink hard" step ("fringe-shrink", default on); env
        // GCS_GPU_CHROMAKEY=0 forces the CPU chain in GL mode.
        // Real frei0r brightness/contrast0r filters (Kdenlive's own
        // "Brightness"/"Contrast" effects), same frei0r-plugins
        // dependency as colorkey above. Verified live (melt vs gst,
        // 7+6 values x 4 input luma levels, byte-identical) to be a
        // plain 1:1 passthrough of the single "Brightness"/"Contrast"
        // property, clamped to [0,1] - no rescale needed. The clamp
        // matters: MLT/melt itself clamps an out-of-range value (e.g.
        // Kdenlive's own UI can write 1.06) before rendering, but
        // GStreamer's property setter silently REJECTS an out-of-range
        // double and keeps the 0.5 default instead - so an unclamped
        // value here would make the effect vanish rather than render
        // like Kdenlive. See KdenliveImporter.cpp's frei0r.brightness/
        // frei0r.contrast0r branch for where the clamp is applied.
        //
        // GL timeline mode: "gccbc" (src/core/gl/gstglbrightcontrast.c) is a
        // closed-form GPU port of the same two frei0r lookups (max error 1
        // of 256 levels), with the same "brightness"/"contrast" property
        // names and 0.5-neutral scale, so the importer/UI params carry over
        // unchanged. The frei0r versions run per frame on one CPU core at
        // native 4K and made video stall at dissolves.
        { "brightness",   { "videoconvert ! video/x-raw,format=RGBA ! frei0r-filter-brightness name=effect0 ! videoconvert",
                            "glcolorconvert ! gccbc name=effect0 ! glcolorconvert" } },
        { "contrast",     { "videoconvert ! video/x-raw,format=RGBA ! frei0r-filter-contrast0r name=effect0 ! videoconvert",
                            "glcolorconvert ! gccbc name=effect0 ! glcolorconvert" } },
        // Plain GStreamer "volume" element (audio/x-raw) - its own
        // GstElementFactory klass ("Filter/Effect/Audio") is how GES
        // already auto-routes every other top-effect here to the right
        // track type (e.g. "colorbalance"/videobalance only ever lands
        // on the video track element), so this needs no special-casing
        // beyond being a normal registry entry. "volume" property is a
        // LINEAR amplitude multiplier (1.0=unity) - verified live
        // (direct PCM sample peak/RMS comparison, not just gst-inspect's
        // stated range) against Kdenlive/MLT's own dB-based "level"
        // property: see KdenliveImporter.cpp's volume branch for the
        // 10^(dB/20) conversion this depends on.
        { "volume",       { "volume name=effect0", nullptr, true } },
        // "location" (the recording's cleaned sound) comes from CleanVoice::resolved(), never from the
        // project. 48 kHz: what the cleaned sound is in; the places are counted in its samples.
        { "cleanvoice",   { "audioconvert ! audioresample ! gcsvoice name=effect0 ! audioconvert ! audioresample", nullptr, true } },
    };
    return table;
}

// GL-mode GPU kill switch. GCS_GPU_EFFECTS is a comma-separated list of
// "-type" / "+type" tokens ("-all" or "none" disable every GPU chain, "+all"
// enables every one incl. gpuDefault=false entries; later tokens win, a
// token naming the type itself wins over an "all"). The legacy
// GCS_GPU_CHROMAKEY=0 means "-colorkey" unless GCS_GPU_EFFECTS names
// colorkey explicitly. Parsed once; the effective set is logged once.
bool gpuAllowed(const QString &type)
{
    struct Policy {
        int all = 0;                // 0 = per-entry default, -1 = all off, +1 = all on
        QHash<QString, bool> explicitType;
    };
    static const Policy policy = []() {
        Policy p;
        const QString env = QString::fromUtf8(qgetenv("GCS_GPU_EFFECTS"));
        for (QString tok : env.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            tok = tok.trimmed();
            if (tok.isEmpty()) continue;
            if (tok == QLatin1String("none")) { p.all = -1; continue; }
            bool on = true;
            if (tok.startsWith(QLatin1Char('-'))) { on = false; tok = tok.mid(1); }
            else if (tok.startsWith(QLatin1Char('+'))) { tok = tok.mid(1); }
            if (tok == QLatin1String("all")) p.all = on ? 1 : -1;
            else if (!tok.isEmpty()) p.explicitType.insert(tok, on);
        }
        if (qgetenv("GCS_GPU_CHROMAKEY") == "0" && !p.explicitType.contains(QStringLiteral("colorkey")))
            p.explicitType.insert(QStringLiteral("colorkey"), false);

        QStringList on, off;
        for (auto it = registry().constBegin(); it != registry().constEnd(); ++it) {
            if (!it->glBinDescription || it->audio) continue;
            bool allowed = p.explicitType.contains(it.key()) ? p.explicitType.value(it.key())
                         : p.all ? p.all > 0 : it->gpuDefault;
            (allowed ? on : off).append(it.key());
        }
        on.sort(); off.sort();
        qInfo().noquote() << "ClipEffects: GL-mode GPU effects on:"
                          << (on.isEmpty() ? QStringLiteral("-") : on.join(QLatin1Char(',')))
                          << "| off:" << (off.isEmpty() ? QStringLiteral("-") : off.join(QLatin1Char(',')));
        return p;
    }();
    if (policy.explicitType.contains(type)) return policy.explicitType.value(type);
    if (policy.all) return policy.all > 0;
    auto it = registry().constFind(type);
    return it != registry().constEnd() && it->gpuDefault;
}

// Property names whose value is a filesystem path and must be resolved
// against the project directory before being handed to GStreamer.
bool isPathParam(const QString &name)
{
    return name == QLatin1String("lut-file") || name == QLatin1String("location");
}

// A param value as the element gets it: a path param resolved against the
// project dir, a grade graph with its LUT paths resolved (resolveGraphPaths()).
QVariant elementParamValue(const QString &name, const QVariant &value, const QString &projectDir)
{
    if (isPathParam(name)) return resolveAssetPath(projectDir, value.toString());
    if (name == QLatin1String(kGradeGraphParam)) return resolveGraphPaths(value.toString(), projectDir);
    return value;
}

// Sets a single named child property on a GESTimelineElement from a
// QVariant, using the property's own GParamSpec to pick the right GValue
// type. This is plain GObject property-introspection bookkeeping (not a
// GES clip/effect lifetime question) - the lookup_child() output GObject
// is unreffed here because we exclusively own that one reference.
bool setChildPropertyFromVariant(GESTimelineElement *element, const QString &propName, const QVariant &value)
{
    GObject *child = nullptr;
    GParamSpec *pspec = nullptr;
    if (!ges_timeline_element_lookup_child(element, propName.toUtf8().constData(), &child, &pspec)) {
        qWarning() << "ClipEffects: no such child property:" << propName;
        return false;
    }

    GValue gval = G_VALUE_INIT;
    g_value_init(&gval, pspec->value_type);
    bool ok = true;
    switch (G_TYPE_FUNDAMENTAL(pspec->value_type)) {
    case G_TYPE_DOUBLE:  g_value_set_double(&gval, value.toDouble()); break;
    case G_TYPE_FLOAT:   g_value_set_float(&gval, static_cast<float>(value.toDouble())); break;
    case G_TYPE_INT:     g_value_set_int(&gval, value.toInt()); break;
    // NOT value.toInt(): an ARGB colour such as 0xFFFFFFFF arrives from
    // JSON as a double above INT_MAX, and QVariant::toInt() fails that
    // conversion and yields 0 (i.e. a fully transparent black) instead.
    case G_TYPE_UINT: {
        bool uok = false;
        const qulonglong uv = value.toULongLong(&uok);
        g_value_set_uint(&gval, static_cast<guint>(uok ? uv : qulonglong(qMax(0, value.toInt()))));
        break;
    }
    case G_TYPE_BOOLEAN: g_value_set_boolean(&gval, value.toBool()); break;
    case G_TYPE_STRING:  g_value_set_string(&gval, value.toString().toUtf8().constData()); break;
    // Enum-valued child properties (e.g. a title source's halignment/
    // valignment). QVariant carries them as the plain integer enum value;
    // a QML/JSON string nick would arrive as a non-numeric QVariant, so
    // accept that form too rather than silently writing 0.
    case G_TYPE_ENUM: {
        bool numOk = false;
        const int enumVal = value.toInt(&numOk);
        if (numOk) {
            g_value_set_enum(&gval, enumVal);
        } else if (GEnumClass *ec = static_cast<GEnumClass *>(g_type_class_ref(pspec->value_type))) {
            const QByteArray nick = value.toString().toUtf8();
            GEnumValue *ev = g_enum_get_value_by_nick(ec, nick.constData());
            if (!ev) ev = g_enum_get_value_by_name(ec, nick.constData());
            if (ev) {
                g_value_set_enum(&gval, ev->value);
            } else {
                qWarning() << "ClipEffects: unknown enum nick" << value.toString() << "for" << propName;
                ok = false;
            }
            g_type_class_unref(ec);
        } else {
            ok = false;
        }
        break;
    }
    default:
        qWarning() << "ClipEffects: unsupported property type for" << propName;
        ok = false;
        break;
    }
    if (ok) ges_timeline_element_set_child_property(element, propName.toUtf8().constData(), &gval);
    g_value_unset(&gval);
    if (child) g_object_unref(child);
    return ok;
}

// The colorimetry the clip's frames have when they reach glcolorconvert in the
// GL source chain (glupload ! glcolorconvert ! glcolorscale), as the string
// "gccbalance"/"gccgamma" expect: the CPU videobalance/gamma elements work on
// the decoder's raw codes (matrix + range of the SOURCE), the GL ones see RGBA
// and need the matrix to get the codes back. "rgb" = the source is RGB (images,
// non-URI clips) - the CPU elements then use their fixed BT.601 integer maths.
// The asset is the clip's CURRENT one, i.e. the proxy when one is in use
// (proxies are written as bt709 / 1:4:0:0, see ProxyGenerator).
// Ownership: ges_extractable_get_asset and ges_uri_clip_asset_get_info are
// transfer none; gst_discoverer_info_get_video_streams and
// gst_discoverer_stream_info_get_caps are transfer full.
QByteArray sourceColorimetryFor(GESClip *clip)
{
    GESAsset *asset = ges_extractable_get_asset(GES_EXTRACTABLE(clip));    // transfer none
    if (!asset || !GES_IS_URI_CLIP_ASSET(asset)) return "rgb";
    GESUriClipAsset *ua = GES_URI_CLIP_ASSET(asset);
    if (ges_uri_clip_asset_is_image(ua)) return "rgb";
    GstDiscovererInfo *info = ges_uri_clip_asset_get_info(ua);             // transfer none
    if (!info) return "bt709";

    QByteArray result = "bt709";
    GList *vids = gst_discoverer_info_get_video_streams(info);             // transfer full
    if (vids) {
        GstCaps *caps = gst_discoverer_stream_info_get_caps(GST_DISCOVERER_STREAM_INFO(vids->data)); // transfer full
        if (caps && gst_caps_get_size(caps) > 0) {
            const GstStructure *st = gst_caps_get_structure(caps, 0);
            const gchar *name = gst_structure_get_name(st);
            int w = 0, h = 0;
            gst_structure_get_int(st, "width", &w);
            gst_structure_get_int(st, "height", &h);
            const gchar *cs = gst_structure_get_string(st, "colorimetry");
            GstVideoColorimetry ci;
            bool raw = g_str_equal(name, "video/x-raw");
            bool isRgb = false;
            if (raw) {
                const gchar *fmt = gst_structure_get_string(st, "format");
                GstVideoFormat vf = fmt ? gst_video_format_from_string(fmt) : GST_VIDEO_FORMAT_UNKNOWN;
                const GstVideoFormatInfo *fi = vf != GST_VIDEO_FORMAT_UNKNOWN ? gst_video_format_get_info(vf) : nullptr;
                isRgb = fi && GST_VIDEO_FORMAT_INFO_IS_RGB(fi);
            }
            if (isRgb) {
                result = "rgb";
            } else if (cs && gst_video_colorimetry_from_string(&ci, cs)) {
                gchar *norm = gst_video_colorimetry_to_string(&ci);        // transfer full
                if (norm) result = norm;
                g_free(norm);
            } else if (w > 0 && h > 0) {
                // No colorimetry in the caps: the same size-based default
                // GStreamer's own video info applies downstream.
                GstVideoInfo vi;
                if (gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_I420, w, h)) {
                    gchar *norm = gst_video_colorimetry_to_string(&vi.colorimetry);
                    if (norm) result = norm;
                    g_free(norm);
                }
            }
        }
        if (caps) gst_caps_unref(caps);
    }
    gst_discoverer_stream_info_list_free(vids);
    return result;
}

void setSourceColorimetry(GESClip *clip, GESEffect *effect)
{
    const QByteArray cs = sourceColorimetryFor(clip);
    setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(effect), QStringLiteral("source-colorimetry"),
                                QString::fromLatin1(cs));
}

// Metadata key used to find an already-applied effect again later by its
// QML-side id (setParam(), and a future enable/reorder/delete UI).
constexpr const char *kEffectIdMetaKey = "gcc-effect-id";
// Which chain applyToClip() actually built: "gpu" (glBinDescription),
// "cpu-wrapped" (gldownload ! cpu ! glupload, GL mode) or "cpu".
constexpr const char *kEffectPathMetaKey = "gcc-effect-path";
constexpr const char *kEffectTypeMetaKey = "gcc-effect-type";

// "transform" (Position and Zoom) is NOT a top effect like every other
// entry in registry() - it sets GstFramePositioner child properties
// (fposx/fposy/fwidth/fheight) directly on the CLIP's own track element,
// because a bolted-on top effect's output caps are pinned to the video
// track's restriction caps (the project's own resolution) and cannot
// express "render the source larger/offset than the frame and let the
// compositor crop it" - which is exactly what Kdenlive's pan_zoom/affine
// does and what the imported project needs (verified live: a GES clip's
// frame positioner scales directly onto the output canvas in one
// resample, same as MLT's affine; a top-effect route would need two
// lossy resamples). These are gfloat properties, so the existing
// setChildPropertyFromVariant() G_TYPE_FLOAT case handles them with no
// changes - only the "set directly on the clip, not a new effect
// element" dispatch is special-cased, in applyToClip()/setParam() below.
bool isTransformParam(const QString &name)
{
    return name == QLatin1String("fposx") || name == QLatin1String("fposy")
        || name == QLatin1String("fwidth") || name == QLatin1String("fheight");
}

bool isFadeParam(const QString &name)
{
    return name == QLatin1String("in") || name == QLatin1String("out");
}

// "fade" (Fade from/to black) is, like "transform", not a top effect -
// it drives a 2-keyframe linear ramp on GstFramePositioner's own
// "alpha" child property via GES's native control-binding mechanism
// (ges_track_element_set_control_source()). Verified live before
// implementing (per project policy - never guess GStreamer/GES
// keyframe behaviour): ges_track_element_get_auto_clamp_control_sources()
// defaults to TRUE and silently corrupts/extrapolates these keyframes
// on every later trim/resize (measured: can even produce alpha values
// outside [0,1], e.g. -0.33 or 4.0) - MUST be disabled on the track
// element before attaching a control source, or the user's first trim
// after import would visibly break the fade. Keyframe times are
// inpoint-relative (GES's internal/source time base - confirmed NOT
// timeline-position-relative: the same keyframe times fade correctly
// regardless of where the clip sits on the timeline, but do nothing at
// all if placed relative to the wrong base), so params carry durations
// ("in"/"out" seconds) rather than absolute timestamps - this function
// reads the clip's own current inpoint/duration to place the keyframes
// correctly. A fade with nothing underneath the clip (the normal case)
// is visually identical to a true fade-to/from-black, since GES's
// video track background is black; stacked on another visible layer it
// would cross-dissolve into that layer instead (not fixed here - no
// such case exists in anything imported/built by this app yet).
// The fade ramp's control points (see applyFade()): media time, from the
// clip's current inpoint/duration. Shared with the live update, which refills
// the existing "alpha" control source in place.
void fillFadePoints(GstTimedValueControlSource *tv, GESClip *clip, double fadeInSec, double fadeOutSec)
{
    GstClockTime inPoint = ges_timeline_element_get_inpoint(GES_TIMELINE_ELEMENT(clip));
    // The source runs in media time; the fades' lengths are timeline seconds.
    const double speed = ClipBuilder::speedOf(clip);
    GstClockTime duration = GstClockTime(std::llround(ges_timeline_element_get_duration(GES_TIMELINE_ELEMENT(clip)) * speed));
    fadeInSec *= speed;
    fadeOutSec *= speed;

    if (fadeInSec > 0.0) {
        GstClockTime n = TimeConv::secToNs(fadeInSec);
        if (n > duration) n = duration;
        gst_timed_value_control_source_set(tv, inPoint, 0.0);
        gst_timed_value_control_source_set(tv, inPoint + n, 1.0);
    }
    if (fadeOutSec > 0.0) {
        GstClockTime n = TimeConv::secToNs(fadeOutSec);
        if (n > duration) n = duration;
        gst_timed_value_control_source_set(tv, inPoint + duration - n, 1.0);
        gst_timed_value_control_source_set(tv, inPoint + duration, 0.0);
    }
}

void applyFade(GESClip *clip, const QJsonObject &params)
{
    double fadeInSec = params.value("in").toDouble(0.0);
    double fadeOutSec = params.value("out").toDouble(0.0);
    if (fadeInSec <= 0.0 && fadeOutSec <= 0.0) return;

    GESTrackElement *te = ges_clip_find_track_element(clip, NULL, GES_TYPE_VIDEO_SOURCE);
    if (!te) {
        qWarning() << "ClipEffects: fade requested but clip has no video track element";
        return;
    }

    ges_track_element_set_auto_clamp_control_sources(te, FALSE);

    GstControlSource *cs = gst_interpolation_control_source_new();
    g_object_set(cs, "mode", GST_INTERPOLATION_MODE_LINEAR, NULL);
    if (!ges_track_element_set_control_source(te, cs, "alpha", "direct-absolute")) {
        qWarning() << "ClipEffects: failed to attach fade control source";
        gst_object_unref(cs);
        gst_object_unref(te);
        return;
    }

    fillFadePoints(GST_TIMED_VALUE_CONTROL_SOURCE(cs), clip, fadeInSec, fadeOutSec);

    // set_control_source() took its own ref on cs (verified: refcount
    // 1->2); the binding itself is what GES/the pipeline keeps alive
    // from here, same "owning container sinks/holds the ref" pattern
    // as everywhere else in this file.
    gst_object_unref(cs);
    gst_object_unref(te);
}

// General keyframed-parameter animation, generalizing applyFade()'s
// 2-point mechanism to N arbitrary points. A param is "animated" when
// its JSON value is an object of the shape {"kf":[{"t":secs,"v":val},...]}
// instead of a plain number - everything else (static params, the
// QML slider UI, hand-written effect JSON) is completely unaffected,
// deliberately NOT unified into a "every param is an N=1 keyframe
// list" representation: verified live that an active control binding
// overrides a plain setChildPropertyFromVariant() write on every
// pipeline sync, so giving every static param a 1-point control
// source would silently break EffectParamSlider.qml's live-preview
// path (which writes the property directly via setParam()).
struct Keyframe { double tSec; double v; };

bool isAnimatedParam(const QJsonValue &v)
{
    return v.isObject() && v.toObject().contains(QLatin1String("kf"));
}

QVector<Keyframe> parseKeyframes(const QJsonValue &v)
{
    QVector<Keyframe> out;
    const QJsonArray arr = v.toObject().value(QLatin1String("kf")).toArray();
    out.reserve(arr.size());
    for (const QJsonValue &kv : arr) {
        QJsonObject o = kv.toObject();
        out.append({ o.value("t").toDouble(), o.value("v").toDouble() });
    }
    return out;
}

// Attaches a linear GstInterpolationControlSource for `prop` on `te`.
// `csTimeOffsetSec` converts each keyframe's CLIP-MEDIA-TIME `tSec`
// (the same time base as the clip's own sourceOffset - one base for
// every param regardless of attachment point, so the importer/caller
// never needs to know which one a given effect uses) into that
// specific track element's own control-source time base. Verified
// live (see TODO.txt) that this base differs by ATTACHMENT POINT, not
// by property: the clip's own source track element (as used by
// "transform" and "fade") uses MEDIA time directly (offset 0); a
// GESBaseEffect top-effect uses CLIP-START-relative time instead
// (offset = the clip's current inpoint) - same underlying GStreamer
// control-source mechanism, different base, both confirmed by direct
// rendered-output measurement, not assumed from documentation.
//
// Also verified live and handled here: ges_track_element_get_auto_clamp_control_sources()
// defaults to TRUE and corrupts keyframe values on every later trim/
// resize (same issue applyFade() already works around) - this MUST be
// disabled per track element, not just once globally, since the flag
// lives on each element separately (a clip's source element and a top
// effect on the same clip each need their own call).
// Writes the keyframe points into `tv` (control-source time = media time -
// csTimeOffsetSec). Shared by applyAnimation() (fresh control source) and
// the live keyframe update (existing control source, after unset_all).
void fillControlSource(GstTimedValueControlSource *tv, const QVector<Keyframe> &kfs, double csTimeOffsetSec)
{
    // A keyframe whose offset time lands negative (e.g. a top-effect's
    // clip-start-relative base pushed earlier than the clip's current
    // inpoint by a head trim) can't be expressed as a GstClockTime and
    // would otherwise just be silently dropped, cutting off the start
    // of the curve: a single synthetic t=0 point holds the linearly-
    // interpolated value at the cut.
    // Before the first control point GStreamer's interpolation control
    // source yields NO value (interpolate_linear_get() returns FALSE, see
    // gstinterpolationcontrolsource.c 1.28), so the property kept whatever
    // it last had - the element default after a rebuild, the old static
    // value after a live update, the last played value after a backwards
    // seek. The curve is meant to hold its first value there (the
    // keyframe editor, the MCP set_keyframes contract), so a first
    // keyframe after t=0 also gets a synthetic t=0 point with its value.
    int firstKept = 0;
    while (firstKept < kfs.size() && kfs[firstKept].tSec - csTimeOffsetSec < 0.0) firstKept++;

    if (firstKept > 0 && firstKept < kfs.size()) {
        double t0 = kfs[firstKept - 1].tSec, v0 = kfs[firstKept - 1].v;
        double t1 = kfs[firstKept].tSec, v1 = kfs[firstKept].v;
        double frac = (t1 > t0) ? (csTimeOffsetSec - t0) / (t1 - t0) : 0.0;
        gst_timed_value_control_source_set(tv, 0, v0 + (v1 - v0) * frac);
    } else if (firstKept >= kfs.size() && !kfs.isEmpty()) {
        // Every keyframe was before the offset - hold the last value.
        gst_timed_value_control_source_set(tv, 0, kfs.last().v);
    } else if (firstKept == 0 && !kfs.isEmpty() && TimeConv::secToNs(kfs.first().tSec - csTimeOffsetSec) > 0) {
        gst_timed_value_control_source_set(tv, 0, kfs.first().v);
    }
    for (int i = firstKept; i < kfs.size(); ++i) {
        GstClockTime t = TimeConv::secToNs(kfs[i].tSec - csTimeOffsetSec);
        gst_timed_value_control_source_set(tv, t, kfs[i].v);
    }
}

bool applyAnimation(GESTrackElement *te, const QString &prop,
                     const QVector<Keyframe> &kfs, double csTimeOffsetSec)
{
    if (kfs.isEmpty()) return false;

    ges_track_element_set_auto_clamp_control_sources(te, FALSE);

    GstControlSource *cs = gst_interpolation_control_source_new();
    g_object_set(cs, "mode", GST_INTERPOLATION_MODE_LINEAR, NULL);
    if (!ges_track_element_set_control_source(te, cs, prop.toUtf8().constData(), "direct-absolute")) {
        qWarning() << "ClipEffects: failed to attach animation control source for" << prop;
        gst_object_unref(cs);
        return false;
    }

    fillControlSource(GST_TIMED_VALUE_CONTROL_SOURCE(cs), kfs, csTimeOffsetSec);

    gst_object_unref(cs);
    return true;
}

// imageoverlay (gdkpixbufoverlay, and any GPU overlay later) needs a
// readable image: with location "" (the UI's default for a fresh effect) or
// a missing file the element fails its start with "Could not load overlay
// image" and the whole preview pipeline stays stuck (verified live
// 2026-12-10; gdkpixbufoverlay only passes through for a NULL location).
// Such an effect is therefore not built at all until a usable file is set -
// choosing a file goes through setClipEffects() (params changed -> rebuild),
// which then adds it.
bool overlayImageUsable(const QJsonObject &params, const QString &projectDir, QString *why)
{
    const QJsonValue v = params.value(QLatin1String("location"));
    const QString loc = v.isString() ? v.toString() : QString();
    if (loc.isEmpty()) { if (why) *why = QStringLiteral("no image chosen"); return false; }
    const QString path = resolveAssetPath(projectDir, loc);
    const QFileInfo fi(path);
    if (!fi.isFile() || !fi.isReadable()) {
        if (why) *why = QStringLiteral("image not readable: ") + path;
        return false;
    }
    return true;
}

GESBaseEffect *findEffectById(GESClip *clip, const QString &effectId)
{
    GList *effects = ges_clip_get_top_effects(clip); // transfer container
    GESBaseEffect *found = nullptr;
    for (GList *l = effects; l != nullptr; l = l->next) {
        GESBaseEffect *effect = GES_BASE_EFFECT(l->data);
        const gchar *id = ges_meta_container_get_string(
            GES_META_CONTAINER(effect), kEffectIdMetaKey);
        if (id && effectId == QString::fromUtf8(id)) {
            found = effect;
            break;
        }
    }
    g_list_free(effects);
    return found;
}

} // namespace

bool isGradeEntry(const QJsonValue &v)
{
    return v.isObject() && v.toObject().value(QLatin1String("type")).toString() == QLatin1String(kGradeType);
}

QJsonArray listEffects(const QJsonArray &effects)
{
    QJsonArray out;
    for (const QJsonValue &v : effects)
        if (!isGradeEntry(v)) out.append(v);
    return out;
}

QJsonObject gradeOf(const QJsonArray &effects)
{
    for (const QJsonValue &v : effects)
        if (isGradeEntry(v)) return v.toObject();
    return QJsonObject();
}

QJsonArray withGrade(const QJsonArray &list, const QJsonObject &grade)
{
    QJsonArray out = listEffects(list);
    if (!grade.isEmpty()) out.append(grade);
    return out;
}

QString gradeGraphJson(const QJsonObject &grade)
{
    // Stored links, or the implicit serial chain of the node order.
    const QJsonArray nodesIn = grade.value(QLatin1String("nodes")).toArray();
    const QJsonValue lv = grade.value(QLatin1String("links"));
    const bool hasLinks = lv.isArray();
    struct Link { QString from, to; int port; int fromPort = 0; };
    QVector<Link> links;
    if (hasLinks) {
        for (const QJsonValue &v : lv.toArray()) {
            const QJsonObject l = v.toObject();
            links.append({l.value(QLatin1String("from")).toString(), l.value(QLatin1String("to")).toString(),
                          l.value(QLatin1String("port")).toInt(0), l.value(QLatin1String("fromPort")).toInt(0)});
        }
    }

    // A corrector with params.lut (+ lutIntensity) runs "correction -> LUT"
    // (Resolve: the node's LUT works after the node's corrections). The
    // stored grade keeps the ONE corrector node; only this generated graph
    // gets a lut3d node behind it, fed by the corrector and taking over its
    // outgoing links, so the engine needs no extra node type or code.
    QSet<QString> used;
    for (const QJsonValue &nv : nodesIn) used.insert(nv.toObject().value(QLatin1String("id")).toString());
    const QJsonArray keyMixers = grade.value(QLatin1String("keyMixers")).toArray();
    for (const QJsonValue &mv : keyMixers) used.insert(mv.toObject().value(QLatin1String("id")).toString());
    QJsonArray nodes;
    QHash<QString, QString> lutOf;      // corrector id -> generated lut3d id
    for (const QJsonValue &nv : nodesIn) {
        const QJsonObject node = nv.toObject();
        const QString id = node.value(QLatin1String("id")).toString();
        const QString type = node.value(QLatin1String("type")).toString();
        QJsonObject params = node.value(QLatin1String("params")).toObject();
        const QString lut = type == QLatin1String("corrector") ? params.value(QLatin1String("lut")).toString() : QString();
        const QJsonValue li = params.value(QLatin1String("lutIntensity"));
        // the object mask: only what the picture needs (its clicks change without the picture)
        const QJsonObject om = params.take(QLatin1String("objectMask")).toObject();
        QJsonArray layers;
        for (const QJsonValue &l : om.value(QLatin1String("layers")).toArray()) {
            // (a fine one that is not made yet, or not to its end, leaves the first one in)
            if (const QString f = l.toObject().value(QLatin1String("file")).toString(); !f.isEmpty()) layers.append(f);
            if (const QString f = l.toObject().value(QLatin1String("fine")).toString(); !f.isEmpty() && om.value(QLatin1String("fine")).toBool()) layers.append(f);
        }
        if (!layers.isEmpty() || om.contains(QLatin1String("object")))
            params.insert(QStringLiteral("objectMask"), QJsonObject{{QStringLiteral("layers"), layers}, {QStringLiteral("grow"), om.value(QLatin1String("grow")).toDouble()},
                {QStringLiteral("soft"), om.value(QLatin1String("soft")).toDouble()}, {QStringLiteral("invert"), om.value(QLatin1String("invert")).toBool()}});
        if (type == QLatin1String("between")) params.remove(QStringLiteral("over"));
        if (type == QLatin1String("corrector")) { params.remove(QStringLiteral("lut")); params.remove(QStringLiteral("lutIntensity")); }
        const bool enabled = node.value(QLatin1String("enabled")).toBool(true);
        QJsonObject n;
        n.insert(QStringLiteral("id"), id);
        n.insert(QStringLiteral("type"), type == QLatin1String("between") ? QStringLiteral("corrector") : type);
        n.insert(QStringLiteral("enabled"), enabled);
        n.insert(QStringLiteral("params"), params);
        nodes.append(n);
        if (lut.isEmpty()) continue;
        QString lid = id + QStringLiteral("~lut");
        while (used.contains(lid)) lid += QLatin1Char('_');
        used.insert(lid);
        lutOf.insert(id, lid);
        // composite-of: the LUT is part of the node, so the engine applies the
        // node's composite mode and matte (qualifier / windows) after the LUT.
        const QJsonObject lp{{QStringLiteral("lut-file"), lut}, {QStringLiteral("intensity"), li.isUndefined() ? QJsonValue(1.0) : li},
                             {QStringLiteral("composite-of"), id}};
        nodes.append(QJsonObject{{QStringLiteral("id"), lid},
                                 {QStringLiteral("type"), QStringLiteral("lut3d")},
                                 {QStringLiteral("enabled"), enabled},
                                 {QStringLiteral("params"), lp}});
    }
    QJsonObject g;
    g.insert(QStringLiteral("nodes"), nodes);
    if (hasLinks || !lutOf.isEmpty()) {
        if (!hasLinks) {        // the implicit chain, made explicit for the rewiring
            QString prev = QStringLiteral("src");
            for (const QJsonValue &nv : nodesIn) {
                const QString id = nv.toObject().value(QLatin1String("id")).toString();
                links.append({prev, id, 0});
                prev = id;
            }
            if (!nodesIn.isEmpty()) links.append({prev, QStringLiteral("out"), 0});
        }
        QJsonArray out;
        // An output of a splitter is a generated node "<id>~r" / "~g" / "~b" (type "channel")
        QHash<QString, bool> splitters;     // id -> enabled
        for (const QJsonValue &nv : nodesIn) {
            const QJsonObject n = nv.toObject();
            if (n.value(QLatin1String("type")).toString() == QLatin1String("splitter"))
                splitters.insert(n.value(QLatin1String("id")).toString(), n.value(QLatin1String("enabled")).toBool(true));
        }
        QHash<QString, QString> channelOf;  // "<splitter>#<output>" -> generated id
        const auto channelNode = [&](const QString &splitter, int c) {
            const QString key = splitter + QLatin1Char('#') + QString::number(c);
            const auto it = channelOf.constFind(key);
            if (it != channelOf.constEnd()) return *it;
            QString cid = splitter + QLatin1Char('~') + QLatin1Char("rgb"[c]);
            while (used.contains(cid)) cid += QLatin1Char('_');
            used.insert(cid);
            channelOf.insert(key, cid);
            nodes.append(QJsonObject{{QStringLiteral("id"), cid}, {QStringLiteral("type"), QStringLiteral("channel")},
                                     {QStringLiteral("enabled"), splitters.value(splitter)},
                                     {QStringLiteral("params"), QJsonObject{{QStringLiteral("channel"), c}}}});
            out.append(QJsonObject{{QStringLiteral("from"), splitter}, {QStringLiteral("to"), cid}, {QStringLiteral("port"), 0}});
            return cid;
        };
        for (const Link &l : std::as_const(links)) {
            const QString from = splitters.contains(l.from) ? channelNode(l.from, qBound(0, l.fromPort, 2))
                                                            : lutOf.value(l.from, l.from);     // the LUT sits behind its corrector
            out.append(QJsonObject{{QStringLiteral("from"), from}, {QStringLiteral("to"), l.to}, {QStringLiteral("port"), l.port}});
        }
        for (auto it = lutOf.constBegin(); it != lutOf.constEnd(); ++it)
            out.append(QJsonObject{{QStringLiteral("from"), it.key()}, {QStringLiteral("to"), it.value()}, {QStringLiteral("port"), 0}});
        g.insert(QStringLiteral("nodes"), nodes);
        g.insert(QStringLiteral("links"), out);
    }
    // A Track Between node does nothing to the picture; what it selects is cut out of the result (TrackBetween.h).
    for (const QJsonValue &nv : nodesIn)
        if (nv.toObject().value(QLatin1String("type")).toString() == QLatin1String("between") && nv.toObject().value(QLatin1String("enabled")).toBool(true))
            g.insert(QStringLiteral("cut"), nv.toObject().value(QLatin1String("id")));
    // The key side: a key comes from and goes to the corrector itself, never
    // its generated LUT node. Positions stay behind (moving is no change).
    const QJsonArray keyLinks = grade.value(QLatin1String("keyLinks")).toArray();
    if (!keyLinks.isEmpty()) {
        QJsonArray mixers;
        for (const QJsonValue &mv : keyMixers) {
            QJsonObject m = mv.toObject();
            m.remove(QStringLiteral("x"));
            m.remove(QStringLiteral("y"));
            mixers.append(m);
        }
        g.insert(QStringLiteral("keyMixers"), mixers);
        g.insert(QStringLiteral("keyLinks"), keyLinks);
    }
    return QString::fromUtf8(QJsonDocument(g).toJson(QJsonDocument::Compact));
}

QString resolveGraphPaths(const QString &graphJson, const QString &projectDir)
{
    QJsonParseError e;
    QJsonDocument d = QJsonDocument::fromJson(graphJson.toUtf8(), &e);
    if (e.error != QJsonParseError::NoError || !d.isObject()) return graphJson;   // the element warns
    QJsonObject g = d.object();
    QJsonArray nodes = g.value(QLatin1String("nodes")).toArray();
    bool changed = false;
    for (int i = 0; i < nodes.size(); ++i) {
        QJsonObject n = nodes[i].toObject();
        QJsonObject p = n.value(QLatin1String("params")).toObject();
        const QString f = p.value(QLatin1String("lut-file")).toString(), r = f.isEmpty() ? f : resolveAssetPath(projectDir, f);
        QJsonObject om = p.value(QLatin1String("objectMask")).toObject();
        const QString pic = p.value(QLatin1String("location")).toString(), pr = pic.isEmpty() ? pic : resolveAssetPath(projectDir, pic);
        if (r == f && pr == pic && om.isEmpty()) continue;
        if (r != f) p.insert(QStringLiteral("lut-file"), r);
        if (pr != pic) p.insert(QStringLiteral("location"), pr);
        if (!om.isEmpty()) {
            QJsonArray layers = om.value(QLatin1String("layers")).toArray();
            for (qsizetype k = 0; k < layers.size(); ++k) layers[k] = resolveAssetPath(projectDir, layers.at(k).toString());
            om.insert(QStringLiteral("layers"), layers);
            p.insert(QStringLiteral("objectMask"), om);
        }
        n.insert(QStringLiteral("params"), p);
        nodes[i] = n;
        changed = true;
    }
    if (!changed) return graphJson;
    g.insert(QStringLiteral("nodes"), nodes);
    return QString::fromUtf8(QJsonDocument(g).toJson(QJsonDocument::Compact));
}

static QJsonObject graphEffect(const QJsonObject &grade)
{
    QJsonObject e;
    e.insert(QStringLiteral("id"), grade.value(QLatin1String("id")).toString());
    e.insert(QStringLiteral("type"), QString::fromLatin1(kGradeGraphType));
    e.insert(QStringLiteral("enabled"), grade.value(QLatin1String("enabled")).toBool(true));
    e.insert(QStringLiteral("params"), QJsonObject{{QString::fromLatin1(kGradeGraphParam), gradeGraphJson(grade)}});
    return e;
}

bool isNodeEffect(const QString &type)
{
    // (as gg_fx_info in gstgradefxcommon.h and PictureEffects.js)
    static const QSet<QString> types{QStringLiteral("blur"), QStringLiteral("mosaic"), QStringLiteral("sharpen"),
                                     QStringLiteral("glow"), QStringLiteral("vignette"), QStringLiteral("grain"),
                                     QStringLiteral("crop"), QStringLiteral("flip"), QStringLiteral("rotate")};
    return types.contains(type);
}

bool isShapeEffect(const QString &type)
{
    return type == QLatin1String("crop") || type == QLatin1String("flip") || type == QLatin1String("rotate");
}

static QJsonObject nodeEffect(const QJsonObject &e)
{
    const QJsonObject fx{{QStringLiteral("type"), e.value(QLatin1String("type"))}, {QStringLiteral("params"), e.value(QLatin1String("params"))}};
    const QJsonObject node{{QStringLiteral("id"), QStringLiteral("fx")}, {QStringLiteral("type"), QStringLiteral("corrector")},
                           {QStringLiteral("params"), QJsonObject{{QStringLiteral("fx"), QJsonArray{fx}}}}};
    const QJsonObject graph{{QStringLiteral("nodes"), QJsonArray{node}}};
    return QJsonObject{{QStringLiteral("id"), e.value(QLatin1String("id"))}, {QStringLiteral("type"), QString::fromLatin1(kFxGraphType)},
                       {QStringLiteral("enabled"), e.value(QLatin1String("enabled")).toBool(true)},
                       {QStringLiteral("params"), QJsonObject{{QString::fromLatin1(kGradeGraphParam),
                                                                QString::fromUtf8(QJsonDocument(graph).toJson(QJsonDocument::Compact))}}}};
}

QJsonArray flatten(const QJsonArray &effects)
{
    QJsonArray out, shape;
    const QJsonArray list = listEffects(effects);
    for (const QJsonValue &v : list) {
        const QJsonObject o = v.toObject();
        const QString type = o.value(QLatin1String("type")).toString();
        if (isShapeEffect(type)) shape.append(nodeEffect(o));
        else if (type == QLatin1String(kTimelineGradeType)) out.append(graphEffect(o));
        else if (isNodeEffect(type)) out.append(nodeEffect(o));
        else out.append(v);
    }
    const QJsonObject grade = gradeOf(effects);
    if (!grade.value(QLatin1String("nodes")).toArray().isEmpty()) out.append(graphEffect(grade));
    for (const QJsonValue &v : std::as_const(shape)) out.append(v);
    return out;
}

QString timelineGraph(const QString &gradeJson, const QString &projectDir)
{
    QJsonObject g = QJsonDocument::fromJson(gradeJson.toUtf8()).object();
    if (g.value(QLatin1String("nodes")).toArray().isEmpty() || !g.value(QLatin1String("enabled")).toBool(true)) return QString();
    // nothing is under the finished picture: no alpha output here (a grade copied from a clip may have one)
    QJsonArray keys;
    for (const QJsonValue &l : g.value(QLatin1String("keyLinks")).toArray())
        if (l.toObject().value(QLatin1String("to")).toString() != QLatin1String("out")) keys.append(l);
    g.insert(QStringLiteral("keyLinks"), keys);
    QJsonArray nodes = g.value(QLatin1String("nodes")).toArray();       // and no tracks over it
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        QJsonObject n = nodes[i].toObject();
        if (n.value(QLatin1String("type")).toString() != QLatin1String("between")) continue;
        n.insert(QStringLiteral("enabled"), false);
        nodes[i] = n;
    }
    g.insert(QStringLiteral("nodes"), nodes);
    return resolveGraphPaths(gradeGraphJson(g), projectDir);
}

GstElement *makeTimelineGrade(const QString &gradeJson, const QString &projectDir, bool glMode)
{
    GstElement *el = gst_element_factory_make(glMode ? "gccgradegraph" : "gcsgradegraph", "gcs-timeline-grade");
    if (!el) {
        qWarning() << "ClipEffects: no grade element for the timeline";
        return nullptr;
    }
    const QByteArray graph = timelineGraph(gradeJson, projectDir).toUtf8();
    g_object_set(el, "bypass-empty", TRUE, "graph", graph.isEmpty() ? nullptr : graph.constData(), nullptr);
    return el;
}

namespace {
GESBaseEffect *gradeEffectOf(GESClip *clip)
{
    if (!clip) return nullptr;
    // ges_clip_get_top_effects(): transfer full (ges-clip.c refs every
    // entry); the clip keeps its own reference, so `found` stays valid.
    GList *effects = ges_clip_get_top_effects(clip);
    GESBaseEffect *found = nullptr;
    for (GList *l = effects; l && !found; l = l->next) {
        const gchar *type = ges_meta_container_get_string(GES_META_CONTAINER(l->data), kEffectTypeMetaKey);
        const gchar *id = ges_meta_container_get_string(GES_META_CONTAINER(l->data), kEffectIdMetaKey);
        if (type && qstrcmp(type, kGradeGraphType) == 0 && qstrcmp(id, kTimelineGradeId) != 0) found = GES_BASE_EFFECT(l->data);
    }
    g_list_free_full(effects, gst_object_unref);
    return found;
}
} // namespace

GstElement *gradeGraphElement(GESClip *clip)
{
    GESBaseEffect *eff = gradeEffectOf(clip);
    if (!eff) return nullptr;
    GObject *child = nullptr;
    GParamSpec *pspec = nullptr;
    if (!ges_timeline_element_lookup_child(GES_TIMELINE_ELEMENT(eff), kGradeGraphParam, &child, &pspec))
        return nullptr;
    // lookup_child: transfer full; the effect bin keeps its own reference,
    // the caller only compares the pointer / sets properties.
    GstElement *el = GST_IS_ELEMENT(child) ? GST_ELEMENT(child) : nullptr;
    if (child) g_object_unref(child);
    return el;
}

// The grade's keyframes are in the clip's media time; the element sees
// clip-start relative stream time and gets the in-point as "time-offset".
// Set with every graph: a head trim without keyframes moves the in-point in
// place, before the first keyframe exists.
void setGradeTimeOffset(GESClip *clip)
{
    if (!clip) return;
    const gint64 in = gint64(ges_timeline_element_get_inpoint(GES_TIMELINE_ELEMENT(clip)));
    GList *effects = ges_clip_get_top_effects(clip);       // transfer full
    for (GList *l = effects; l; l = l->next) {
        const gchar *type = ges_meta_container_get_string(GES_META_CONTAINER(l->data), kEffectTypeMetaKey);
        if (type && (qstrcmp(type, kGradeGraphType) == 0 || qstrcmp(type, kFxGraphType) == 0 || qstrcmp(type, "cleanvoice") == 0))   // its own, that of the timeline inside, effects
            ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(l->data), "time-offset", in, NULL);
    }
    g_list_free_full(effects, gst_object_unref);
}

bool setGradeProbe(GESClip *clip, const QString &nodeId, int width)
{
    GESBaseEffect *eff = gradeEffectOf(clip);
    if (!eff) return false;
    bool ok = setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(eff), QStringLiteral("probe-width"), width);
    return setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(eff), QStringLiteral("probe-node"), nodeId) && ok;
}

bool setGradeNodeThumbs(GESClip *clip, bool on, int width)
{
    GESBaseEffect *eff = gradeEffectOf(clip);
    if (!eff) return false;
    bool ok = setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(eff), QStringLiteral("node-thumb-width"), width);
    return setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(eff), QStringLiteral("node-thumbs"), on) && ok;
}

// Public re-export of the internal helper above, so TitleClips (and any
// future shared GES-application layer) writes child properties through
// exactly one implementation.
bool setChildProperty(GESTimelineElement *element, const QString &propName, const QVariant &value)
{
    return setChildPropertyFromVariant(element, propName, value);
}

QString resolveAssetPath(const QString &projectDir, const QString &path)
{
    if (path.isEmpty()) return path;
    QString p = path;
    if (p.startsWith(QLatin1String("file://"))) p = p.mid(7);
    if (QFileInfo(p).isAbsolute()) return p;
    if (projectDir.isEmpty()) return p;
    return QDir(projectDir).filePath(p);
}

void applyToClip(GESClip *clip, const QString &effectsJson, const QString &projectDir, bool glMode,
                 DisabledEffects disabled)
{
    if (effectsJson.isEmpty() || effectsJson == QLatin1String("[]")) return;

    QJsonParseError parseErr;
    QJsonDocument doc = QJsonDocument::fromJson(effectsJson.toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isArray()) {
        qWarning() << "ClipEffects::applyToClip: invalid effects JSON:" << parseErr.errorString();
        return;
    }

    // A grade entry runs after the list (flatten()); an old app version
    // without flatten() skips the unknown "grade" type below.
    const QJsonArray entries = flatten(doc.array());
    const auto &reg = registry();
    for (const QJsonValue &v : entries) {
        QJsonObject obj = v.toObject();
        const bool enabled = obj.value("enabled").toBool(true);
        QString type = obj.value("type").toString();
        // transform/fade are not top effects (no "active" property): a
        // disabled one always stays skipped.
        if (!enabled && (disabled == DisabledEffects::Skip || type == QLatin1String("transform")
                         || type == QLatin1String("fade"))) continue;

        if (type == QLatin1String("transform")) {
            // At most one per clip - a second one would silently fight
            // the first over the same four properties.
            QJsonObject params = obj.value("params").toObject();
            GESTrackElement *transformTe = nullptr;
            for (auto pit = params.constBegin(); pit != params.constEnd(); ++pit) {
                if (isAnimatedParam(pit.value())) {
                    if (!transformTe) transformTe = ges_clip_find_track_element(clip, NULL, GES_TYPE_VIDEO_SOURCE);
                    if (transformTe) {
                        // Clip's own source element - media-time base, offset 0.
                        applyAnimation(transformTe, pit.key(), parseKeyframes(pit.value()), 0.0);
                    }
                    continue;
                }
                setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(clip), pit.key(), pit.value().toVariant());
            }
            if (transformTe) gst_object_unref(transformTe);
            continue;
        }

        if (type == QLatin1String("fade")) {
            applyFade(clip, obj.value("params").toObject());
            continue;
        }

        auto it = reg.find(type);
        if (it == reg.constEnd()) {
            qWarning() << "ClipEffects: unknown effect type:" << type;
            continue;
        }
        if (type == QLatin1String("imageoverlay")) {
            QString why;
            if (!overlayImageUsable(obj.value("params").toObject(), projectDir, &why)) {
                qInfo().noquote() << "ClipEffects: image overlay" << obj.value("id").toString()
                                  << "not built:" << why;
                continue;
            }
        }

        QByteArray binDesc = it->binDescription;
        QByteArray wrapped = QByteArray("gldownload ! ") + it->binDescription + " ! glupload";
        bool triedGpu = false;
        const char *path = "cpu";
        QJsonObject params = obj.value("params").toObject();
        if (glMode && !it->audio) {
            bool useGpu = it->glBinDescription && gpuAllowed(type);
            if (useGpu && it->glEligible) {
                QString why;
                if (!it->glEligible(params, projectDir, &why)) {
                    useGpu = false;
                    static QSet<QString> logged;
                    if (!logged.contains(type)) {
                        logged.insert(type);
                        qInfo() << "ClipEffects: GPU chain not eligible for" << type << "-" << why
                                << "- using CPU chain";
                    }
                }
            }
            if (useGpu) { binDesc = it->glBinDescription; triedGpu = true; path = "gpu"; }
            else { binDesc = wrapped; path = "cpu-wrapped"; }
        }
        GESEffect *effect = ges_effect_new(binDesc.constData());
        if (!effect && triedGpu) {
            qWarning() << "ClipEffects: GPU chain unavailable for" << type << "- falling back to CPU chain";
            binDesc = wrapped;
            path = "cpu-wrapped";
            effect = ges_effect_new(binDesc.constData());
        }
        if (!effect) {
            qWarning() << "ClipEffects: ges_effect_new failed for" << type << "(" << binDesc << ")";
            continue;
        }
        if (qstrcmp(path, "gpu") == 0 && it->glSetup) it->glSetup(clip, effect);

        QString id = obj.value("id").toString();
        ges_meta_container_set_string(GES_META_CONTAINER(effect), kEffectIdMetaKey, id.toUtf8().constData());
        ges_meta_container_set_string(GES_META_CONTAINER(effect), kEffectPathMetaKey, path);
        ges_meta_container_set_string(GES_META_CONTAINER(effect), kEffectTypeMetaKey, type.toUtf8().constData());
        // Disabled effects (AddInactive) are built in but inactive; set before
        // the add so no parent-clip can_set_active path is involved.
        if (!enabled) ges_track_element_set_active(GES_TRACK_ELEMENT(effect), FALSE);

        for (auto pit = params.constBegin(); pit != params.constEnd(); ++pit) {
            if (isAnimatedParam(pit.value())) continue; // applied below, after the effect is in the clip
            const QVariant val = elementParamValue(pit.key(), pit.value().toVariant(), projectDir);
            setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(effect), pit.key(), val);
        }

        GError *err = nullptr;
        // GES applies a top effect at a HIGHER index to the source BEFORE
        // lower ones, so inserting each at index 0 makes array order ==
        // processing order (first array entry runs first), matching
        // MLT/Kdenlive filter order. Index -1 would reverse it.
        // A clip's speed comes after its effects (ClipBuilder::applySpeed()).
        if (!ges_clip_add_top_effect(clip, GES_BASE_EFFECT(effect), ClipBuilder::userEffectIndex(clip), &err)) {
            qWarning() << "ClipEffects: ges_clip_add_top_effect failed for" << type
                       << ":" << (err ? err->message : "unknown error");
            if (err) g_error_free(err);
            // Do NOT touch `effect` here: ges_container_add() ref_sinks the
            // floating effect and drops that ref again on failure, so it is
            // already finalized. Verified live on GES 1.28.8 (2026-11-18):
            // a weak ref fired inside the failed add, and the old
            // ref_sink+unref cleanup here produced "g_object_ref_sink:
            // assertion 'G_IS_OBJECT (object)' failed" (use-after-free) in
            // the app for an audio effect on a clip without audio.
            continue;
        }
        if (!enabled && ges_track_element_is_active(GES_TRACK_ELEMENT(effect)))
            qWarning() << "ClipEffects: disabled effect active after add" << id;
        if (type == QLatin1String(kGradeGraphType) || type == QLatin1String(kFxGraphType) || type == QLatin1String("cleanvoice")) setGradeTimeOffset(clip);
        // A top-effect's control-source time base is CLIP-START-relative,
        // not media-time (verified live - different from the clip's own
        // source element, see applyAnimation()'s comment), so the offset
        // to convert this JSON's media-time keyframes is the clip's
        // current inpoint.
        {
            double inPointSec = (double)ges_timeline_element_get_inpoint(GES_TIMELINE_ELEMENT(clip)) / GST_SECOND;
            for (auto pit = params.constBegin(); pit != params.constEnd(); ++pit) {
                if (!isAnimatedParam(pit.value())) continue;
                applyAnimation(GES_TRACK_ELEMENT(effect), pit.key(), parseKeyframes(pit.value()), inPointSec);
            }
        }
        // INTENTIONALLY NOT UNREFFED past this point: ges_clip_add_top_effect()
        // sinks the floating ref, same pattern as every other GES
        // add-to-container call in this codebase (see TimelineEngine::
        // addClipToGES()'s comment on ges_layer_add_asset()) - flagged for
        // live empirical verification per project policy, not yet confirmed
        // under valgrind/ASan for THIS specific call.
    }
}

bool setParam(GESClip *clip, const QString &effectId, const QString &param,
              const QVariant &value, const QString &projectDir)
{
    GESBaseEffect *effect = findEffectById(clip, effectId);
    if (effect && param == QLatin1String("location")) {
        // Never hand an unusable image to a running overlay element (see
        // overlayImageUsable()); setClipEffects() handles location changes.
        QJsonObject p;
        p.insert(QStringLiteral("location"), value.toString());
        QString why;
        if (!overlayImageUsable(p, projectDir, &why)) {
            qWarning().noquote() << "ClipEffects::setParam: refusing overlay location:" << why;
            return false;
        }
    }
    const char *kind = effect ? ges_meta_container_get_string(GES_META_CONTAINER(effect), kEffectTypeMetaKey) : nullptr;
    if (kind && qstrcmp(kind, kFxGraphType) == 0 && param != QLatin1String(kGradeGraphParam)) {
        // one value of the effect: its graph with that value
        GObject *child = nullptr;
        if (!ges_timeline_element_lookup_child(GES_TIMELINE_ELEMENT(effect), kGradeGraphParam, &child, nullptr)) return false;
        gchar *now = nullptr;
        g_object_get(child, kGradeGraphParam, &now, nullptr);
        QJsonObject g = QJsonDocument::fromJson(QByteArray(now)).object();
        g_free(now);
        g_object_unref(child);
        QJsonObject n = g.value(QLatin1String("nodes")).toArray().first().toObject(), p = n.value(QLatin1String("params")).toObject();
        QJsonObject fx = p.value(QLatin1String("fx")).toArray().first().toObject(), v = fx.value(QLatin1String("params")).toObject();
        v.insert(param, QJsonValue::fromVariant(value));
        fx.insert(QStringLiteral("params"), v);
        p.insert(QStringLiteral("fx"), QJsonArray{fx});
        n.insert(QStringLiteral("params"), p);
        g.insert(QStringLiteral("nodes"), QJsonArray{n});
        return setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(effect), QString::fromLatin1(kGradeGraphParam),
                                           QString::fromUtf8(QJsonDocument(g).toJson(QJsonDocument::Compact)));
    }
    if (effect) {
        if (param == QLatin1String(kGradeGraphParam)) setGradeTimeOffset(clip);
        return setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(effect), param,
                                           elementParamValue(param, value, projectDir));
    }
    // No top-effect with this id - "transform" has none to find, by
    // design (see isTransformParam()'s comment): it lives on the clip
    // itself. A real param name match is enough signal here since no
    // top-effect in the registry uses these names.
    if (isTransformParam(param)) {
        return setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(clip), param, value);
    }
    if (isFadeParam(param)) {
        // Live-preview only (same as every other setParam() call - see
        // TimelineEngine::setClipEffectParam()'s callers): this rebuilds
        // the fade with ONLY the side being dragged, so the OTHER side's
        // fade (if any) briefly disappears during the drag instead of
        // being preserved - applyToClip()'s full rebuild on commit
        // (setClipEffects() -> updateTimelineEngine()) always re-applies
        // both sides correctly from the clip's real, persisted params,
        // so this is a cosmetic preview gap, not a data-loss risk.
        QJsonObject params;
        params[param] = value.toDouble();
        applyFade(clip, params);
        return true;
    }
    qWarning() << "ClipEffects::setParam: effect id not found on clip:" << effectId;
    return false;
}

// ---- In-place (live) updates ----

namespace {

// A keyframe list the live path accepts: a non-empty {"kf":[...]} of
// {t: number, v: number} objects and nothing else in the object.
bool liveKeyframesValid(const QJsonValue &v)
{
    if (!isAnimatedParam(v)) return false;
    const QJsonObject o = v.toObject();
    if (o.size() != 1) return false;
    const QJsonValue arr = o.value(QLatin1String("kf"));
    if (!arr.isArray() || arr.toArray().isEmpty()) return false;
    for (const QJsonValue &k : arr.toArray()) {
        const QJsonObject ko = k.toObject();
        if (!k.isObject() || !ko.value(QLatin1String("t")).isDouble() || !ko.value(QLatin1String("v")).isDouble())
            return false;
    }
    return true;
}

// "transform" (Position and Zoom) and "fade" live on the clip's own video
// source (GstFramePositioner child properties), not on a top effect.
constexpr const char *kTransformProps[] = { "fposx", "fposy", "fwidth", "fheight" };

bool isSourceEntryType(const QString &type)
{
    return type == QLatin1String("transform") || type == QLatin1String("fade");
}

// A transform / fade entry's params the live path can apply exactly like
// applyToClip(): transform = only the four positioner keys, each a number or
// a valid keyframe list; fade = only "in" / "out", numbers.
bool sourceEntryLiveValid(const QString &type, const QJsonObject &params)
{
    for (auto it = params.begin(); it != params.end(); ++it) {
        if (type == QLatin1String("transform")) {
            if (!isTransformParam(it.key())) return false;
            if (!it.value().isDouble() && !liveKeyframesValid(it.value())) return false;
        } else {
            if (!isFadeParam(it.key()) || !it.value().isDouble()) return false;
        }
    }
    return true;
}

// The clip's video source track element (transfer full) or nullptr.
GESTrackElement *videoSourceOf(GESClip *clip)
{
    return ges_clip_find_track_element(clip, NULL, GES_TYPE_VIDEO_SOURCE);
}

// What GES's own auto positioning (gstframepositioner.c auto_position(), GES
// 1.28.8) gives a positioner that was never set: the source's natural size
// fitted into the track's restriction size keeping its aspect, centred; all
// zero (= unscaled at 0,0) when the natural size equals the track size or a
// size is unknown. Once any position/size property has been set on a
// positioner GES never auto-positions it again (user_positioned), so a
// transform switched off in place must write these values itself - exactly
// what a rebuild without the transform leaves. Same inputs as GES uses:
// ges_video_source_get_natural_size() and the track's restriction caps.
void freshPositionerValues(GESTrackElement *te, double out[4])
{
    out[0] = out[1] = out[2] = out[3] = 0.0;
    gint nw = 0, nh = 0;
    if (!GES_IS_VIDEO_SOURCE(te) || !ges_video_source_get_natural_size(GES_VIDEO_SOURCE(te), &nw, &nh))
        return;
    GESTrack *track = ges_track_element_get_track(te);   // transfer none
    if (!track) return;
    GstCaps *caps = nullptr;
    g_object_get(track, "restriction-caps", &caps, NULL);   // transfer full
    gint tw = 0, th = 0;
    if (caps && gst_caps_get_size(caps) > 0) {
        const GstStructure *st = gst_caps_get_structure(caps, 0);
        if (!gst_structure_get_int(st, "width", &tw)) tw = 0;
        if (!gst_structure_get_int(st, "height", &th)) th = 0;
    }
    if (caps) gst_caps_unref(caps);
    if (!tw || !th || !nw || !nh) return;
    if (tw == nw && th == nh) return;
    double sh = gst_util_uint64_scale_int(nh, tw, nw);
    double sw = tw;
    if (sh > th) {
        sh = th;
        sw = gst_util_uint64_scale_int(nw, th, nh);
    }
    out[0] = MAX(0, (tw - sw) / 2.f);
    out[1] = MAX(0, (th - sh) / 2.f);
    out[2] = sw;
    out[3] = sh;
}

// Replaces the points of an existing control binding's timed-value source in
// place (the binding and its control source stay; the source locks itself
// for set/unset). False when `te` has no such binding.
bool refillBinding(GESTrackElement *te, const char *prop, const QVector<Keyframe> &kfs, double offsetSec,
                   bool &ok)
{
    GstControlBinding *binding = ges_track_element_get_control_binding(te, prop);   // transfer none
    if (!binding) return false;
    GstControlSource *cs = nullptr;
    g_object_get(binding, "control-source", &cs, NULL);   // transfer full
    if (cs && GST_IS_TIMED_VALUE_CONTROL_SOURCE(cs)) {
        GstTimedValueControlSource *tv = GST_TIMED_VALUE_CONTROL_SOURCE(cs);
        gst_timed_value_control_source_unset_all(tv);
        fillControlSource(tv, kfs, offsetSec);
    } else {
        ok = false;
    }
    if (cs) gst_object_unref(cs);
    return true;
}

// A static value on a positioner property: any keyframe binding on it goes
// first (it would override the value on every sync, see applyAnimation()).
bool setSourceStatic(GESTrackElement *te, const char *prop, double value)
{
    if (ges_track_element_get_control_binding(te, prop))   // transfer none
        ges_track_element_remove_control_binding(te, prop);
    return setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(te), QString::fromLatin1(prop), value);
}

// The transform entry's state on the live positioner, as a rebuild leaves it:
// enabled with params -> each property its number / keyframes (media-time
// base 0, as applyToClip()), a missing one 0 (the positioner's initial value;
// GES does not auto-position a positioner that has any value set); disabled
// or no params -> freshPositionerValues().
bool applyTransformLive(GESClip *clip, bool enabled, const QJsonObject &params)
{
    GESTrackElement *te = videoSourceOf(clip);
    if (!te) return false;
    bool ok = true;
    const bool active = enabled && !params.isEmpty();
    double fresh[4];
    if (!active) freshPositionerValues(te, fresh);
    for (int i = 0; i < 4; ++i) {
        const char *prop = kTransformProps[i];
        const QJsonValue v = active ? params.value(QLatin1String(prop)) : QJsonValue();
        if (active && isAnimatedParam(v)) {
            const QVector<Keyframe> kfs = parseKeyframes(v);
            if (!refillBinding(te, prop, kfs, 0.0, ok) && !applyAnimation(te, QString::fromLatin1(prop), kfs, 0.0))
                ok = false;
        } else if (!setSourceStatic(te, prop, active ? v.toDouble(0.0) : fresh[i])) {
            ok = false;
        }
    }
    gst_object_unref(te);
    return ok;
}

// The fade entry's state on the live positioner's "alpha": active -> the
// existing ramp's points replaced (else a new one, applyFade()); inactive ->
// no binding and alpha 1.0 (the positioner's initial value).
bool applyFadeLive(GESClip *clip, bool enabled, const QJsonObject &params)
{
    GESTrackElement *te = videoSourceOf(clip);
    if (!te) return false;
    bool ok = true;
    const double in = params.value(QLatin1String("in")).toDouble(0.0);
    const double out = params.value(QLatin1String("out")).toDouble(0.0);
    if (enabled && (in > 0.0 || out > 0.0)) {
        GstControlBinding *binding = ges_track_element_get_control_binding(te, "alpha");   // transfer none
        if (binding) {
            GstControlSource *cs = nullptr;
            g_object_get(binding, "control-source", &cs, NULL);   // transfer full
            if (cs && GST_IS_TIMED_VALUE_CONTROL_SOURCE(cs)) {
                GstTimedValueControlSource *tv = GST_TIMED_VALUE_CONTROL_SOURCE(cs);
                gst_timed_value_control_source_unset_all(tv);
                fillFadePoints(tv, clip, in, out);
            } else {
                ok = false;
            }
            if (cs) gst_object_unref(cs);
        } else {
            applyFade(clip, params);
            ok = ges_track_element_get_control_binding(te, "alpha") != nullptr;
        }
    } else if (!setSourceStatic(te, "alpha", 1.0)) {
        ok = false;
    }
    gst_object_unref(te);
    return ok;
}

// Param ops for one effect whose params changed (other fields equal).
bool planParamOps(const QString &id, const QString &type, const QJsonObject &pa, const QJsonObject &pb,
                  QVector<LiveOp> &ops)
{
    // Only real top effects: transform/fade live on the clip's own source
    // element (keyframe time base 0, applyFade's own ramp), unknown types are
    // not built at all. An image overlay is live for its numeric/enum params;
    // its location is a path param (below) and must pass overlayImageUsable
    // via the rebuild path, and an overlay that is not built (no usable
    // image) has no element, so canApplyLive() refuses it -> rebuild.
    if (!registry().contains(type)) return false;
    QSet<QString> keys;
    for (auto it = pa.begin(); it != pa.end(); ++it) keys.insert(it.key());
    for (auto it = pb.begin(); it != pb.end(); ++it) keys.insert(it.key());
    for (const QString &k : std::as_const(keys)) {
        const QJsonValue va = pa.value(k), vb = pb.value(k);
        if (va == vb) continue;
        // A removed param: the rebuild leaves the element default, a live
        // update could not know that default - rebuild.
        if (vb.isUndefined()) return false;
        if (isPathParam(k) && type != QLatin1String("cleanvoice")) return false;
        LiveOp op;
        op.effectId = id;
        op.type = type;
        op.param = k;
        if (isAnimatedParam(vb)) {
            if (!liveKeyframesValid(vb)) return false;
            op.kind = LiveOp::SetKeyframes;
            op.keyframesJson = QString::fromUtf8(QJsonDocument(vb.toObject()).toJson(QJsonDocument::Compact));
        } else if (vb.isDouble() || vb.isBool()) {
            op.kind = LiveOp::SetParam;
            op.value = vb.toVariant();
        } else if (vb.isString() && type == QLatin1String("imageoverlay")
                   && k == QLatin1String("positioning-mode")) {
            op.kind = LiveOp::SetParam;     // enum nick, handled by setChildPropertyFromVariant
            op.value = vb.toVariant();
        } else if (vb.isString() && type == QLatin1String("curves") && k == QLatin1String("curve-points")) {
            // gcccurves takes a new point string in place (rebuilds its
            // table on the next frame; the curve editor sets it live too).
            op.kind = LiveOp::SetParam;
            op.value = vb.toVariant();
        } else if (vb.isString() && (type == QLatin1String(kGradeGraphType) || type == QLatin1String(kFxGraphType))
                   && k == QLatin1String(kGradeGraphParam)) {
            // The whole grade as one string: the element re-plans it in
            // place (LUT paths resolved in applyLive()).
            op.kind = LiveOp::SetParam;
            op.value = vb.toVariant();
        } else if (vb.isString() && type == QLatin1String("cleanvoice") && k == QLatin1String("location")) {
            op.kind = LiveOp::SetParam;     // the cleaned sound is there now: heard from the next buffer on
            op.value = vb.toVariant();
        } else {
            return false;   // strings (curve points, ...), arrays, objects
        }
        ops.append(op);
    }
    return true;
}

} // namespace

bool planLiveUpdate(const QString &oldJson, const QString &newJson, QVector<LiveOp> &ops)
{
    auto parse = [](const QString &j, QJsonArray &out) {
        if (j.isEmpty() || j == QLatin1String("[]")) { out = QJsonArray(); return true; }
        QJsonParseError e;
        QJsonDocument d = QJsonDocument::fromJson(j.toUtf8(), &e);
        if (e.error != QJsonParseError::NoError || !d.isArray()) return false;
        out = d.array();
        return true;
    };
    QJsonArray a, b;
    if (!parse(oldJson, a) || !parse(newJson, b)) return false;
    // (the clip gives a part of its picture to the layer above, or no longer: CutLayer::addTap())
    if ((TrackBetween::overTrack(oldJson, 1) > 0) != (TrackBetween::overTrack(newJson, 1) > 0)) return false;
    // Compared on what applyToClip() builds: the grade is ONE "gradegraph"
    // effect after the list; any change of its nodes, params or links is a
    // change of its "graph" string -> SetParam (no rebuild), the grade's own
    // enable -> SetEnabled; only a grade appearing/disappearing rebuilds.
    a = flatten(a);
    b = flatten(b);
    if (a.size() != b.size()) return false;
    // Nothing that applyToClip() uses changed (e.g. only a grade node's
    // label or x/y - not part of the graph string): no op, no rebuild.
    if (a == b) return true;
    // At most one transform / fade per clip (a second would fight the first
    // over the same positioner properties; applyToClip() applies both).
    int nTransform = 0, nFade = 0;
    for (const QJsonValue &v : std::as_const(b)) {
        const QString t = v.toObject().value("type").toString();
        if (t == QLatin1String("transform")) ++nTransform;
        if (t == QLatin1String("fade")) ++nFade;
    }
    if (nTransform > 1 || nFade > 1) return false;
    QSet<QString> seen;
    QVector<LiveOp> planned;
    for (int i = 0; i < a.size(); ++i) {
        QJsonObject oa = a[i].toObject(), ob = b[i].toObject();
        const QString id = oa.value("id").toString();
        const QString type = oa.value("type").toString();
        if (id.isEmpty() || id != ob.value("id").toString() || seen.contains(id)) return false;
        seen.insert(id);
        if (type != ob.value("type").toString()) return false;
        const bool ea = oa.value("enabled").toBool(true);
        const bool eb = ob.value("enabled").toBool(true);
        oa.remove("enabled"); ob.remove("enabled");
        const QJsonObject pa = oa.take("params").toObject();
        const QJsonObject pb = ob.take("params").toObject();
        if (oa != ob) return false;
        if (isSourceEntryType(type)) {
            // Re-applied as a whole on the clip's positioner (applyLive()).
            if (pa == pb && ea == eb) continue;
            if (!sourceEntryLiveValid(type, pb)) return false;
            LiveOp op;
            op.kind = LiveOp::ApplySourceEntry;
            op.effectId = id; op.type = type; op.enabled = eb;
            op.paramsJson = QString::fromUtf8(QJsonDocument(pb).toJson(QJsonDocument::Compact));
            planned.append(op);
            continue;
        }
        if (pa != pb && !planParamOps(id, type, pa, pb, planned)) return false;
        if (ea != eb) {
            if (!registry().contains(type)) return false; // transform, fade, unknown
            LiveOp op;
            op.kind = LiveOp::SetEnabled;
            op.effectId = id; op.type = type; op.enabled = eb;
            planned.append(op);
        }
    }
    ops += planned;
    return !planned.isEmpty();
}

bool canApplyLive(GESClip *clip, const QVector<LiveOp> &ops)
{
    if (!clip) return false;
    for (const LiveOp &op : ops) {
        if (op.kind == LiveOp::ApplySourceEntry) {
            // The clip's video source must expose the positioner property.
            GESTrackElement *te = videoSourceOf(clip);
            if (!te) return false;
            GObject *child = nullptr;
            const bool found = ges_timeline_element_lookup_child(
                GES_TIMELINE_ELEMENT(te), op.type == QLatin1String("fade") ? "alpha" : "fposx", &child, nullptr);
            if (child) g_object_unref(child);
            gst_object_unref(te);
            if (!found) return false;
            continue;
        }
        GESBaseEffect *eff = findEffectById(clip, op.effectId);
        if (!eff) return false;
        if (op.kind == LiveOp::SetEnabled) continue;
        // The param must be a real child property of the built effect
        // (lookup_child: transfer full on the child object).
        GObject *child = nullptr;
        GParamSpec *pspec = nullptr;
        if (!ges_timeline_element_lookup_child(GES_TIMELINE_ELEMENT(eff), op.param.toUtf8().constData(),
                                               &child, &pspec))
            return false;
        if (child) g_object_unref(child);
        if (op.kind == LiveOp::SetKeyframes) {
            // A keyframe curve drives a numeric property only.
            const GType t = G_TYPE_FUNDAMENTAL(pspec->value_type);
            if (t != G_TYPE_DOUBLE && t != G_TYPE_FLOAT && t != G_TYPE_INT && t != G_TYPE_UINT
                && t != G_TYPE_INT64 && t != G_TYPE_UINT64)
                return false;
        }
    }
    return true;
}

bool applyLive(GESClip *clip, const QVector<LiveOp> &ops, const QString &projectDir,
               bool &needsCommit, bool &needsRefresh)
{
    bool ok = true;
    for (const LiveOp &op : ops) {
        if (op.kind == LiveOp::ApplySourceEntry) {
            const QJsonObject params = QJsonDocument::fromJson(op.paramsJson.toUtf8()).object();
            const bool done = op.type == QLatin1String("transform") ? applyTransformLive(clip, op.enabled, params)
                                                                     : applyFadeLive(clip, op.enabled, params);
            if (!done) {
                qWarning() << "ClipEffects::applyLive:" << op.type << "update failed for" << op.effectId;
                ok = false;
            }
            needsRefresh = true;
            continue;
        }
        GESBaseEffect *eff = findEffectById(clip, op.effectId);
        if (!eff) { ok = false; continue; }
        GESTrackElement *te = GES_TRACK_ELEMENT(eff);
        const QByteArray prop = op.param.toUtf8();
        switch (op.kind) {
        case LiveOp::SetEnabled:
            if ((bool)ges_track_element_is_active(te) != op.enabled) {
                ges_track_element_set_active(te, op.enabled ? TRUE : FALSE);
                needsCommit = true;
            }
            if ((bool)ges_track_element_is_active(te) != op.enabled) {
                qWarning() << "ClipEffects::applyLive: set_active did not take effect for" << op.effectId;
                ok = false;
            }
            break;
        case LiveOp::SetParam:
            // A static value replaces a keyframe curve: the binding would
            // override the property on every sync (see applyAnimation()).
            // remove_control_binding: GES's own counterpart of
            // set_control_source (unparents the binding, drops it from the
            // element's table).
            if (ges_track_element_get_control_binding(te, prop.constData()))   // transfer none
                ges_track_element_remove_control_binding(te, prop.constData());
            if (op.param == QLatin1String(kGradeGraphParam)) setGradeTimeOffset(clip);
            if (!setChildPropertyFromVariant(GES_TIMELINE_ELEMENT(eff), op.param,
                                             elementParamValue(op.param, op.value, projectDir)))
                ok = false;
            needsRefresh = true;
            break;
        case LiveOp::SetKeyframes: {
            const QVector<Keyframe> kfs =
                parseKeyframes(QJsonDocument::fromJson(op.keyframesJson.toUtf8()).object());
            if (kfs.isEmpty()) { ok = false; break; }
            // Same time base as applyToClip(): a top effect's control source
            // is clip-start relative, i.e. media time minus the inpoint.
            const double inPointSec =
                (double)ges_timeline_element_get_inpoint(GES_TIMELINE_ELEMENT(clip)) / GST_SECOND;
            // Re-point an existing curve in place, else attach a new one.
            if (!refillBinding(te, prop.constData(), kfs, inPointSec, ok)
                && !applyAnimation(te, op.param, kfs, inPointSec)) {
                ok = false;
            }
            needsRefresh = true;
            break;
        }
        }
    }
    return ok;
}

QVariantMap paramDebug(GESClip *clip, const QString &effectId, const QString &param,
                       const QVariantList &timelineSec)
{
    QVariantMap m;
    m["found"] = false;
    if (!clip) return m;
    // A top effect by id; transform / fade params (no top effect) are read on
    // the clip's own video source (positioner).
    GESTrackElement *te = nullptr;
    if (GESBaseEffect *eff = findEffectById(clip, effectId)) {
        te = GES_TRACK_ELEMENT(gst_object_ref(eff));
    } else if (isTransformParam(param) || param == QLatin1String("alpha")) {
        te = videoSourceOf(clip);
    }
    if (!te) return m;
    struct Unref { GESTrackElement *t; ~Unref() { gst_object_unref(t); } } unrefTe{te};
    const QByteArray prop = param.toUtf8();
    GObject *child = nullptr;
    GParamSpec *pspec = nullptr;
    if (!ges_timeline_element_lookup_child(GES_TIMELINE_ELEMENT(te), prop.constData(), &child, &pspec)) return m;
    m["found"] = true;
    GValue cur = G_VALUE_INIT;
    g_value_init(&cur, pspec->value_type);
    g_object_get_property(child, pspec->name, &cur);
    GValue asDouble = G_VALUE_INIT;
    g_value_init(&asDouble, G_TYPE_DOUBLE);
    if (G_VALUE_HOLDS_STRING(&cur)) m["value"] = QString::fromUtf8(g_value_get_string(&cur));
    else if (g_value_transform(&cur, &asDouble)) m["value"] = g_value_get_double(&asDouble);
    g_value_unset(&asDouble);
    g_value_unset(&cur);
    g_object_unref(child);

    GstControlBinding *binding = ges_track_element_get_control_binding(te, prop.constData());   // transfer none
    m["animated"] = binding != nullptr;
    if (!binding) return m;
    const GstClockTime clipStart = ges_timeline_element_get_start(GES_TIMELINE_ELEMENT(clip));
    QVariantList values;
    for (const QVariant &tv : timelineSec) {
        const double sec = tv.toDouble();
        const qint64 ns = qint64(std::llround(sec * GST_SECOND)) - qint64(clipStart);
        if (ns < 0) { values.append(QVariant()); continue; }
        GValue *gv = gst_control_binding_get_value(binding, GstClockTime(ns));   // transfer full
        if (!gv) { values.append(QVariant()); continue; }
        GValue d = G_VALUE_INIT;
        g_value_init(&d, G_TYPE_DOUBLE);
        values.append(g_value_transform(gv, &d) ? QVariant(g_value_get_double(&d)) : QVariant());
        g_value_unset(&d);
        g_value_unset(gv);
        g_free(gv);
    }
    m["values"] = values;
    QVariantList points;
    GstControlSource *cs = nullptr;
    g_object_get(binding, "control-source", &cs, NULL);   // transfer full
    if (cs && GST_IS_TIMED_VALUE_CONTROL_SOURCE(cs)) {
        GList *all = gst_timed_value_control_source_get_all(GST_TIMED_VALUE_CONTROL_SOURCE(cs));   // list only
        for (GList *l = all; l; l = l->next) {
            const GstControlPoint *p = static_cast<const GstControlPoint *>(l->data);
            points.append(QVariantMap{{"t", double(p->timestamp) / GST_SECOND}, {"v", p->value}});
        }
        g_list_free(all);
    }
    if (cs) gst_object_unref(cs);
    m["points"] = points;
    return m;
}

QVariantList effectsDebug(GESClip *clip)
{
    QVariantList out;
    if (!clip) return out;
    GList *effects = ges_clip_get_top_effects(clip);
    for (GList *l = effects; l; l = l->next) {
        GESTrackElement *te = GES_TRACK_ELEMENT(l->data);
        QVariantMap m;
        const gchar *id = ges_meta_container_get_string(GES_META_CONTAINER(te), kEffectIdMetaKey);
        m["id"] = id ? QString::fromUtf8(id) : QString();
        const gchar *type = ges_meta_container_get_string(GES_META_CONTAINER(te), kEffectTypeMetaKey);
        m["type"] = type ? QString::fromUtf8(type) : QString();
        const gchar *path = ges_meta_container_get_string(GES_META_CONTAINER(te), kEffectPathMetaKey);
        m["path"] = path ? QString::fromUtf8(path) : QString();
        // gldownload elements inside the effect's own bin (0 on the GPU path).
        int gldownloadCount = 0;
        QStringList factories;      // every element in the effect's bin (tests)
        GstElement *el = ges_track_element_get_element(te); // transfer none
        if (el && GST_IS_BIN(el)) {
            GstIterator *iter = gst_bin_iterate_recurse(GST_BIN(el));
            GValue item = G_VALUE_INIT;
            bool done = false;
            while (!done) {
                switch (gst_iterator_next(iter, &item)) {
                case GST_ITERATOR_OK: {
                    GstElement *child = GST_ELEMENT(g_value_get_object(&item));
                    GstElementFactory *f = gst_element_get_factory(child); // transfer none
                    if (f && g_strcmp0(GST_OBJECT_NAME(f), "gldownload") == 0) ++gldownloadCount;
                    if (f) factories.append(QString::fromUtf8(GST_OBJECT_NAME(f)));
                    g_value_reset(&item);
                    break;
                }
                case GST_ITERATOR_RESYNC: gldownloadCount = 0; factories.clear(); gst_iterator_resync(iter); break;
                default: done = true; break;
                }
            }
            g_value_unset(&item);
            gst_iterator_free(iter);
        }
        m["gldownloadCount"] = gldownloadCount;
        m["factories"] = factories;
        m["active"] = (bool)ges_track_element_is_active(te);
        GstElement *nle = ges_track_element_get_nleobject(te);
        gboolean nleActive = FALSE;
        if (nle) g_object_get(nle, "active", &nleActive, NULL);
        m["nleActive"] = (bool)nleActive;
        out.append(m);
    }
    g_list_free_full(effects, gst_object_unref);
    return out;
}

} // namespace ClipEffects
