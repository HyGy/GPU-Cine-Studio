#include "SubtitlePainter.h"

#include <QGuiApplication>
#include <QPainter>
#include <QTextLayout>
#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef signals
#undef signals
#endif
#include <gst/gst.h>
#include <gst/video/video-overlay-composition.h>
#include <gst/video/video.h>
#define signals Q_SIGNALS

SubtitleLook SubtitleLook::fromMap(const QVariantMap &m)
{
    const auto number = [&](const char *key, double fallback, double low, double high) {
        bool ok = false;
        const double v = m.value(QLatin1String(key)).toDouble(&ok);
        return ok && std::isfinite(v) ? std::clamp(v, low, high) : fallback;
    };
    SubtitleLook l;
    l.place = m.value(QStringLiteral("place"), QStringLiteral("bottom")).toString();
    l.distance = number("distance", 6, 0, 90);
    l.size = number("size", 5, 1, 40);
    l.background = number("background", 55, 0, 100);
    l.colour = QColor(m.value(QStringLiteral("colour")).toString());
    if (!l.colour.isValid()) l.colour = Qt::white;
    l.font = QGuiApplication::font();
    if (const QString f = m.value(QStringLiteral("font")).toString(); !f.isEmpty()) l.font.setFamilies({f});
    l.font.setBold(m.value(QStringLiteral("bold")).toBool());
    l.font.setHintingPreference(QFont::PreferNoHinting);        // the same widths at every size
    l.font.setPixelSize(std::max(1, qRound(l.size / 100 * 1080)));
    return l;
}

QRectF SubtitlePainter::paint(QPainter *p, const QSizeF &picture, const SubtitleLook &look, const QString &text)
{
    if (text.trimmed().isEmpty() || picture.width() < 1 || picture.height() < 1) return {};
    const double H = 1080, k = picture.height() / H, W = picture.width() / k, width = W * 0.9;
    const double letters = look.font.pixelSize(), pad = letters * 0.3;

    QString t = text.trimmed();
    t.replace(QLatin1Char('\n'), QChar::LineSeparator);
    QTextLayout layout(t, look.font);
    QTextOption option(Qt::AlignHCenter);
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(option);
    layout.beginLayout();
    double y = 0, widest = 0;
    for (QTextLine line = layout.createLine(); line.isValid(); line = layout.createLine()) {
        line.setLineWidth(width);
        line.setPosition(QPointF(0, y));
        y += line.height();
        widest = std::max(widest, line.naturalTextWidth());
    }
    layout.endLayout();

    const double w = std::min(W, widest + 2.4 * pad), h = y + pad, gap = H * look.distance / 100;
    const double top = look.place == QLatin1String("top") ? gap : look.place == QLatin1String("middle") ? (H - h) / 2 : H - h - gap;
    const QRectF box((W - w) / 2, top, w, h);
    if (p) {
        p->save();
        p->scale(k, k);
        p->setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
        if (look.background > 0) {
            p->setPen(Qt::NoPen);
            p->setBrush(QColor::fromRgbF(0, 0, 0, float(look.background / 100)));
            p->drawRoundedRect(box, 6, 6);
        }
        const QPointF at((W - width) / 2, top + pad / 2);
        QTextLayout::FormatRange all;
        all.start = 0;
        all.length = int(t.size());
        all.format.setForeground(QColor(0, 0, 0, 200));
        all.format.setTextOutline(QPen(QColor(0, 0, 0, 200), letters * 0.08, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        layout.draw(p, at, {all});
        all.format = QTextCharFormat();
        all.format.setForeground(look.colour);
        layout.draw(p, at, {all});
        p->restore();
    }
    return QRectF(box.x() * k, box.y() * k, box.width() * k, box.height() * k);
}

QImage SubtitlePainter::image(const QSize &picture, const SubtitleLook &look, const QString &text, QPoint *pos)
{
    const double edge = std::ceil(look.font.pixelSize() * 0.3 * picture.height() / 1080);       // letters over the box's edge
    const QRect r = paint(nullptr, picture, look, text).adjusted(-edge, -edge, edge, edge).toAlignedRect().intersected(QRect(QPoint(), picture));
    if (r.isEmpty()) return {};
    QImage img(r.size(), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.translate(-r.topLeft());
    paint(&p, picture, look, text);
    p.end();
    *pos = r.topLeft();
    return img;
}

namespace {

struct Burner {
    QSize picture;
    SubtitleLook look;
    QVector<SubtitleLine> lines;
    int drawn = -1;                                     // the line `made` shows
    GstVideoOverlayComposition *made = nullptr;
    ~Burner() { if (made) gst_video_overlay_composition_unref(made); }
};

// "draw" of overlaycomposition, streaming thread: transfer full, nullptr = nothing
GstVideoOverlayComposition *draw(GstElement *, GstSample *sample, gpointer data)
{
    auto *b = static_cast<Burner *>(data);
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    const GstSegment *segment = gst_sample_get_segment(sample);
    if (!buffer || !GST_BUFFER_PTS_IS_VALID(buffer)) return nullptr;
    const guint64 t = gst_segment_to_stream_time(segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
    if (!GST_CLOCK_TIME_IS_VALID(t)) return nullptr;
    const double sec = double(t) / GST_SECOND + 0.001;  // times are on frames: a rounded one is not the frame before
    const auto after = std::upper_bound(b->lines.cbegin(), b->lines.cend(), sec, [](double s, const SubtitleLine &l) { return s < l.start; });
    if (after == b->lines.cbegin() || (after - 1)->end <= sec) return nullptr;
    const int i = int(after - b->lines.cbegin()) - 1;
    if (i != b->drawn) {
        if (b->made) gst_video_overlay_composition_unref(b->made);
        b->made = nullptr;
        b->drawn = i;
        QPoint pos;
        const QImage img = SubtitlePainter::image(b->picture, b->look, b->lines[i].text, &pos);
        if (!img.isNull()) {
            GstBuffer *px = gst_buffer_new_allocate(nullptr, gsize(img.width()) * 4 * img.height(), nullptr);
            GstMapInfo map;
            gst_buffer_map(px, &map, GST_MAP_WRITE);
            for (int y = 0; y < img.height(); ++y)
                std::memcpy(map.data + gsize(y) * img.width() * 4, img.constScanLine(y), size_t(img.width()) * 4);
            gst_buffer_unmap(px, &map);
            gst_buffer_add_video_meta(px, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_OVERLAY_COMPOSITION_FORMAT_RGB, img.width(), img.height());
            GstVideoOverlayRectangle *r = gst_video_overlay_rectangle_new_raw(px, pos.x(), pos.y(), img.width(), img.height(),
                                                                              GST_VIDEO_OVERLAY_FORMAT_FLAG_PREMULTIPLIED_ALPHA);
            b->made = gst_video_overlay_composition_new(r);
            gst_video_overlay_rectangle_unref(r);
            gst_buffer_unref(px);
        }
    }
    return b->made ? gst_video_overlay_composition_ref(b->made) : nullptr;
}

} // namespace

void *SubtitlePainter::makeElement(const QSize &picture, const SubtitleLook &look, const QVector<SubtitleLine> &lines, bool gl)
{
    GstElement *over = gst_element_factory_make("overlaycomposition", nullptr);
    GstElement *flat = gl ? gst_element_factory_make("gloverlaycompositor", nullptr) : nullptr;
    if (!over || (gl && !flat)) {
        for (GstElement *e : {over, flat}) if (e) { gst_object_ref_sink(e); gst_object_unref(e); }
        return nullptr;
    }
    auto *b = new Burner{picture, look, lines};
    std::sort(b->lines.begin(), b->lines.end(), [](const SubtitleLine &x, const SubtitleLine &y) { return x.start < y.start; });
    g_signal_connect_data(over, "draw", G_CALLBACK(draw), b, [](gpointer d, GClosure *) { delete static_cast<Burner *>(d); }, GConnectFlags(0));
    if (!flat) return over;
    GstElement *bin = gst_bin_new("gcs-subtitles");
    gst_bin_add_many(GST_BIN(bin), over, flat, nullptr);
    gst_element_link(over, flat);
    GstPad *pad = gst_element_get_static_pad(over, "sink");
    gst_element_add_pad(bin, gst_ghost_pad_new("sink", pad));
    gst_object_unref(pad);
    pad = gst_element_get_static_pad(flat, "src");
    gst_element_add_pad(bin, gst_ghost_pad_new("src", pad));
    gst_object_unref(pad);
    return bin;
}

SubtitleItem::SubtitleItem(QQuickItem *parent) : QQuickPaintedItem(parent)
{
    setAntialiasing(true);
    connect(this, &QQuickItem::widthChanged, this, [this] { update(); emit changed(); });
    connect(this, &QQuickItem::heightChanged, this, [this] { update(); emit changed(); });
}

void SubtitleItem::setLook(const QVariantMap &look)
{
    if (look == m_look) return;
    m_look = look;
    update();
    emit changed();
}

void SubtitleItem::setText(const QString &text)
{
    if (text == m_text) return;
    m_text = text;
    update();
    emit changed();
}

void SubtitleItem::paint(QPainter *p)
{
    SubtitlePainter::paint(p, size(), SubtitleLook::fromMap(m_look), m_text);
}
