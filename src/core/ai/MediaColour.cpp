#include "MediaColour.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMutex>
#include <QMutexLocker>
#include <QUrl>

#include <functional>

#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>
#include <gst/video/video.h>

namespace {

const QJsonValue kNull{QJsonValue::Null};

QJsonValue str(const QString &s) { return s.isEmpty() ? kNull : QJsonValue(s); }

QString primariesName(GstVideoColorPrimaries p)
{
    switch (p) {
    case GST_VIDEO_COLOR_PRIMARIES_BT709: return QStringLiteral("bt709");
    case GST_VIDEO_COLOR_PRIMARIES_BT470M: return QStringLiteral("bt470m");
    case GST_VIDEO_COLOR_PRIMARIES_BT470BG: return QStringLiteral("bt470bg");
    case GST_VIDEO_COLOR_PRIMARIES_SMPTE170M: return QStringLiteral("smpte170m");
    case GST_VIDEO_COLOR_PRIMARIES_SMPTE240M: return QStringLiteral("smpte240m");
    case GST_VIDEO_COLOR_PRIMARIES_FILM: return QStringLiteral("film");
    case GST_VIDEO_COLOR_PRIMARIES_BT2020: return QStringLiteral("bt2020");
    case GST_VIDEO_COLOR_PRIMARIES_ADOBERGB: return QStringLiteral("adobergb");
    case GST_VIDEO_COLOR_PRIMARIES_SMPTEST428: return QStringLiteral("smptest428");
    case GST_VIDEO_COLOR_PRIMARIES_SMPTERP431: return QStringLiteral("smpterp431");
    case GST_VIDEO_COLOR_PRIMARIES_SMPTEEG432: return QStringLiteral("smpteeg432");
    case GST_VIDEO_COLOR_PRIMARIES_EBU3213: return QStringLiteral("ebu3213");
    default: return QString();
    }
}

QString transferName(GstVideoTransferFunction t)
{
    switch (t) {
    case GST_VIDEO_TRANSFER_GAMMA10: return QStringLiteral("linear");
    case GST_VIDEO_TRANSFER_GAMMA18: return QStringLiteral("gamma18");
    case GST_VIDEO_TRANSFER_GAMMA20: return QStringLiteral("gamma20");
    case GST_VIDEO_TRANSFER_GAMMA22: return QStringLiteral("gamma22");
    case GST_VIDEO_TRANSFER_BT709: return QStringLiteral("bt709");
    case GST_VIDEO_TRANSFER_SMPTE240M: return QStringLiteral("smpte240m");
    case GST_VIDEO_TRANSFER_SRGB: return QStringLiteral("srgb");
    case GST_VIDEO_TRANSFER_GAMMA28: return QStringLiteral("gamma28");
    case GST_VIDEO_TRANSFER_LOG100: return QStringLiteral("log100");
    case GST_VIDEO_TRANSFER_LOG316: return QStringLiteral("log316");
    case GST_VIDEO_TRANSFER_BT2020_12: return QStringLiteral("bt2020-12");
    case GST_VIDEO_TRANSFER_ADOBERGB: return QStringLiteral("adobergb");
    case GST_VIDEO_TRANSFER_BT2020_10: return QStringLiteral("bt2020-10");
    case GST_VIDEO_TRANSFER_SMPTE2084: return QStringLiteral("smpte2084");
    case GST_VIDEO_TRANSFER_ARIB_STD_B67: return QStringLiteral("arib-std-b67");
    default: return QString();
    }
}

QString matrixName(GstVideoColorMatrix m)
{
    switch (m) {
    case GST_VIDEO_COLOR_MATRIX_RGB: return QStringLiteral("rgb");
    case GST_VIDEO_COLOR_MATRIX_FCC: return QStringLiteral("fcc");
    case GST_VIDEO_COLOR_MATRIX_BT709: return QStringLiteral("bt709");
    case GST_VIDEO_COLOR_MATRIX_BT601: return QStringLiteral("bt601");
    case GST_VIDEO_COLOR_MATRIX_SMPTE240M: return QStringLiteral("smpte240m");
    case GST_VIDEO_COLOR_MATRIX_BT2020: return QStringLiteral("bt2020");
    default: return QString();
    }
}

QJsonValue num(int v) { return v > 0 ? QJsonValue(v) : kNull; }

// caps of the first video stream -> the "colour" object
QJsonObject colourFromCaps(GstCaps *caps)
{
    QJsonObject o;
    const GstStructure *s = (caps && gst_caps_get_size(caps) > 0) ? gst_caps_get_structure(caps, 0) : nullptr;
    QString colorimetry, format, chroma, profile;
    guint dl = 0, dc = 0;
    if (s) {
        if (const gchar *c = gst_structure_get_string(s, "colorimetry")) colorimetry = QString::fromUtf8(c);
        if (const gchar *c = gst_structure_get_string(s, "format")) format = QString::fromUtf8(c);
        if (const gchar *c = gst_structure_get_string(s, "chroma-format")) chroma = QString::fromUtf8(c);
        if (const gchar *c = gst_structure_get_string(s, "profile")) profile = QString::fromUtf8(c);
        gst_structure_get_uint(s, "bit-depth-luma", &dl);
        gst_structure_get_uint(s, "bit-depth-chroma", &dc);
    }
    QJsonValue prim = kNull, trc = kNull, mat = kNull, range = kNull;
    QJsonValue primIso = kNull, trcIso = kNull, matIso = kNull;
    if (!colorimetry.isEmpty()) {
        GstVideoColorimetry ci;
        if (gst_video_colorimetry_from_string(&ci, colorimetry.toUtf8().constData())) {
            prim = str(primariesName(ci.primaries));
            trc = str(transferName(ci.transfer));
            mat = str(matrixName(ci.matrix));
            range = str(MediaColour::rangeName(int(ci.range)));
            // H.273 code points, what ffprobe / the standards tables use
            primIso = num(int(gst_video_color_primaries_to_iso(ci.primaries)));
            trcIso = num(int(gst_video_transfer_function_to_iso(ci.transfer)));
            matIso = num(int(gst_video_color_matrix_to_iso(ci.matrix)));
        }
    }
    o.insert(QStringLiteral("colorimetry"), str(colorimetry));
    o.insert(QStringLiteral("primaries"), prim);
    o.insert(QStringLiteral("transfer"), trc);
    o.insert(QStringLiteral("matrix"), mat);
    o.insert(QStringLiteral("range"), range);
    o.insert(QStringLiteral("primariesIso"), primIso);
    o.insert(QStringLiteral("transferIso"), trcIso);
    o.insert(QStringLiteral("matrixIso"), matIso);
    o.insert(QStringLiteral("bitDepthLuma"), num(int(dl)));
    o.insert(QStringLiteral("bitDepthChroma"), num(int(dc)));
    o.insert(QStringLiteral("chromaFormat"), str(chroma));
    o.insert(QStringLiteral("pixelFormat"), str(format));
    o.insert(QStringLiteral("profile"), str(profile));
    return o;
}

QString tagString(const GstTagList *tags, const char *tag)
{
    gchar *v = nullptr;
    if (!tags || !gst_tag_list_get_string(tags, tag, &v) || !v) return QString();
    const QString r = QString::fromUtf8(v).trimmed();
    g_free(v);
    return r;
}

QJsonObject tagsJson(const GstTagList *tags)
{
    QString comment;
    if (tags) {
        const guint n = gst_tag_list_get_tag_size(tags, GST_TAG_COMMENT);
        QStringList parts;
        for (guint i = 0; i < n; ++i) {
            gchar *v = nullptr;
            if (gst_tag_list_get_string_index(tags, GST_TAG_COMMENT, i, &v) && v) {
                const QString p = QString::fromUtf8(v).trimmed();
                if (!p.isEmpty() && !parts.contains(p)) parts << p;
                g_free(v);
            }
        }
        comment = parts.join(QLatin1Char('\n'));
    }
    QString created;
    if (tags) {
        GstDateTime *dt = nullptr;
        if (gst_tag_list_get_date_time(tags, GST_TAG_DATE_TIME, &dt) && dt) {
            gchar *iso = gst_date_time_to_iso8601_string(dt);
            if (iso) { created = QString::fromUtf8(iso); g_free(iso); }
            gst_date_time_unref(dt);
        }
        if (created.isEmpty()) {
            GDate *d = nullptr;
            if (gst_tag_list_get_date(tags, GST_TAG_DATE, &d) && d) {
                if (g_date_valid(d))
                    created = QStringLiteral("%1-%2-%3").arg(g_date_get_year(d), 4, 10, QLatin1Char('0'))
                                  .arg(g_date_get_month(d), 2, 10, QLatin1Char('0'))
                                  .arg(g_date_get_day(d), 2, 10, QLatin1Char('0'));
                g_date_free(d);
            }
        }
    }
    // "Key=Value, Key=Value" camera comments (DJI: "Type=Normal, HQ=Normal, RS=On, Mode=P")
    QJsonObject fields;
    if (!comment.contains(QLatin1Char('\n'))) {
        const QStringList kv = comment.split(QLatin1Char(','), Qt::SkipEmptyParts);
        bool all = !kv.isEmpty();
        QJsonObject f;
        for (const QString &p : kv) {
            const int eq = p.indexOf(QLatin1Char('='));
            if (eq <= 0) { all = false; break; }
            f.insert(p.left(eq).trimmed(), p.mid(eq + 1).trimmed());
        }
        if (all) fields = f;
    }
    QJsonObject o;
    o.insert(QStringLiteral("cameraMake"), str(tagString(tags, GST_TAG_DEVICE_MANUFACTURER)));
    o.insert(QStringLiteral("cameraModel"), str(tagString(tags, GST_TAG_DEVICE_MODEL)));
    o.insert(QStringLiteral("creationTime"), str(created));
    o.insert(QStringLiteral("encoder"), str(tagString(tags, GST_TAG_ENCODER)));
    o.insert(QStringLiteral("application"), str(tagString(tags, GST_TAG_APPLICATION_NAME)));
    o.insert(QStringLiteral("comment"), str(comment));
    o.insert(QStringLiteral("commentFields"), fields.isEmpty() ? kNull : QJsonValue(fields));
    return o;
}

// MP4/MOV moov/udta text atoms that qtdemux does not turn into tags (DJI
// writes the camera model as a bare "\xa9mdl" atom: "DJI Osmo Action").
// Returns atom type -> text for \xa9mak, \xa9mod, \xa9mdl. Read-only, a few small reads.
QHash<QByteArray, QString> udtaTexts(const QString &path)
{
    QHash<QByteArray, QString> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    const qint64 fileSize = f.size();
    // children of the box spanning [begin, end): calls fn(type, payloadPos, payloadSize)
    auto walk = [&f](qint64 begin, qint64 end, const std::function<bool(const QByteArray &, qint64, qint64)> &fn) {
        qint64 pos = begin;
        for (int guard = 0; pos + 8 <= end && guard < 4096; ++guard) {
            if (!f.seek(pos)) return;
            const QByteArray h = f.read(16);
            if (h.size() < 8) return;
            quint64 size = (quint64(uchar(h[0])) << 24) | (quint64(uchar(h[1])) << 16) | (quint64(uchar(h[2])) << 8) | uchar(h[3]);
            const QByteArray type = h.mid(4, 4);
            qint64 hdr = 8;
            if (size == 1 && h.size() >= 16) {
                size = 0;
                for (int i = 8; i < 16; ++i) size = (size << 8) | uchar(h[i]);
                hdr = 16;
            } else if (size == 0) {
                size = quint64(end - pos);
            }
            if (size < quint64(hdr) || pos + qint64(size) > end) return;
            if (!fn(type, pos + hdr, qint64(size) - hdr)) return;
            pos += qint64(size);
        }
    };
    walk(0, fileSize, [&](const QByteArray &type, qint64 mp, qint64 ms) {
        if (type != "moov") return true;
        walk(mp, mp + ms, [&](const QByteArray &t2, qint64 up, qint64 us) {
            if (t2 != "udta") return true;
            walk(up, up + us, [&](const QByteArray &t3, qint64 p, qint64 n) {
                if ((t3 == "\xa9mak" || t3 == "\xa9mod" || t3 == "\xa9mdl") && n > 0 && n < 512 && f.seek(p)) {
                    QByteArray d = f.read(n);
                    // QuickTime international text: u16 length + u16 language, then the text
                    if (d.size() > 4) {
                        const int len = (uchar(d[0]) << 8) | uchar(d[1]);
                        if (len > 0 && len + 4 <= d.size()) d = d.mid(4, len);
                    }
                    const int z = d.indexOf('\0');
                    if (z >= 0) d.truncate(z);
                    const QString txt = QString::fromUtf8(d).trimmed();
                    if (!txt.isEmpty() && txt.at(0).isPrint()) out.insert(t3, txt);
                }
                return true;
            });
            return true;            // a file may carry more than one udta
        });
        return false;
    });
    return out;
}

struct Entry { qint64 size = -1; qint64 mtime = 0; QJsonObject json; };
QMutex g_mutex;
QHash<QString, Entry> g_cache;

QJsonObject doProbe(const QString &path)
{
    QJsonObject out;
    out.insert(QStringLiteral("colour"), kNull);
    out.insert(QStringLiteral("tags"), tagsJson(nullptr));
    out.insert(QStringLiteral("probed"), false);
    if (path.isEmpty() || !gst_is_initialized()) return out;
    GError *err = nullptr;
    GstDiscoverer *disc = gst_discoverer_new(8 * GST_SECOND, &err);
    if (!disc) { if (err) g_error_free(err); return out; }
    const QByteArray uri = QUrl::fromLocalFile(path).toEncoded();
    GstDiscovererInfo *info = gst_discoverer_discover_uri(disc, uri.constData(), &err);
    if (err) { g_error_free(err); err = nullptr; }
    if (info) {
        const GstDiscovererResult res = gst_discoverer_info_get_result(info);
        if (res == GST_DISCOVERER_OK || res == GST_DISCOVERER_MISSING_PLUGINS) {
            out.insert(QStringLiteral("probed"), true);
            // container (global) tags + the first video / audio stream's own
            GstTagList *merged = nullptr;
            if (const GstTagList *g = gst_discoverer_info_get_tags(info)) merged = gst_tag_list_copy(g);
            GList *vs = gst_discoverer_info_get_video_streams(info);
            if (vs) {
                auto *vi = GST_DISCOVERER_STREAM_INFO(vs->data);
                if (const GstTagList *t = gst_discoverer_stream_info_get_tags(vi)) {
                    GstTagList *m2 = gst_tag_list_merge(merged, t, GST_TAG_MERGE_KEEP);
                    if (merged) gst_tag_list_unref(merged);
                    merged = m2;
                }
                GstCaps *caps = gst_discoverer_stream_info_get_caps(vi);
                out.insert(QStringLiteral("colour"), colourFromCaps(caps));
                if (caps) gst_caps_unref(caps);
                gst_discoverer_stream_info_list_free(vs);
            }
            QJsonObject tj = tagsJson(merged);
            // camera make / model the demuxer did not report (DJI's bare \xa9mdl atom)
            if (tj.value(QStringLiteral("cameraModel")).isNull() || tj.value(QStringLiteral("cameraMake")).isNull()) {
                const auto ud = udtaTexts(path);
                const QString model = ud.value("\xa9mod", ud.value("\xa9mdl"));
                if (tj.value(QStringLiteral("cameraModel")).isNull() && !model.isEmpty())
                    tj.insert(QStringLiteral("cameraModel"), model);
                const QString make = ud.value("\xa9mak");      // only what the file says, nothing inferred
                if (tj.value(QStringLiteral("cameraMake")).isNull() && !make.isEmpty())
                    tj.insert(QStringLiteral("cameraMake"), make);
            }
            out.insert(QStringLiteral("tags"), tj);
            if (merged) gst_tag_list_unref(merged);
        }
        gst_discoverer_info_unref(info);
    }
    g_object_unref(disc);
    return out;
}

} // namespace

QString MediaColour::rangeName(int r)
{
    switch (r) {
    case GST_VIDEO_COLOR_RANGE_0_255: return QStringLiteral("full");
    case GST_VIDEO_COLOR_RANGE_16_235: return QStringLiteral("limited");
    default: return QString();
    }
}

QJsonObject MediaColour::probe(const QString &localPath)
{
    const QFileInfo fi(localPath);
    if (localPath.isEmpty() || !fi.isFile()) return doProbe(QString());
    const qint64 mt = fi.lastModified().toMSecsSinceEpoch();
    {
        QMutexLocker l(&g_mutex);
        const auto it = g_cache.constFind(localPath);
        if (it != g_cache.constEnd() && it->size == fi.size() && it->mtime == mt) return it->json;
    }
    const QJsonObject r = doProbe(localPath);
    if (r.value(QStringLiteral("probed")).toBool()) {
        QMutexLocker l(&g_mutex);
        g_cache.insert(localPath, Entry{fi.size(), mt, r});
    }
    return r;
}
