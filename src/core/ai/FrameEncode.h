#ifndef FRAMEENCODE_H
#define FRAMEENCODE_H

#include <QBuffer>
#include <QByteArray>
#include <QImage>
#include <QSize>
#include <QString>

#include <algorithm>
#include <cmath>

// Scaling + encoding of one preview frame for the preview_frame MCP tool
// (pure Qt Gui; unit-tested in tests/unit/tst_frameencode). No GStreamer,
// no GL: the caller hands in the already-downloaded RGBA image.
namespace FrameEncode {

// `src` scaled so the longer side is at most maxDim, aspect ratio kept,
// never upscaled (src itself when it already fits).
inline QSize fitSize(const QSize &src, int maxDim)
{
    if (src.isEmpty() || maxDim < 1) return src;
    const int longer = std::max(src.width(), src.height());
    if (longer <= maxDim) return src;
    const double k = double(maxDim) / double(longer);
    return QSize(std::max(1, int(std::lround(src.width() * k))), std::max(1, int(std::lround(src.height() * k))));
}

struct Result {
    bool ok = false;
    QString error;          // unsupported_format | encode_failed
    QByteArray bytes;
    QString mimeType;
    int width = 0;
    int height = 0;
};

// format: "png" | "jpeg". quality: jpeg only (1..100). The alpha channel is
// dropped (the preview canvas is opaque): a full-size png has exactly the
// preview's RGB bytes.
inline Result encode(const QImage &rgba, int maxDim, const QString &format, int quality)
{
    Result r;
    const QString fmt = format.toLower();
    if (fmt != QLatin1String("png") && fmt != QLatin1String("jpeg")) {
        r.error = QStringLiteral("unsupported_format");
        return r;
    }
    if (rgba.isNull()) {
        r.error = QStringLiteral("encode_failed");
        return r;
    }
    QImage img = rgba.convertToFormat(QImage::Format_RGB888);
    const QSize to = fitSize(img.size(), maxDim);
    if (to != img.size()) img = img.scaled(to, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QBuffer buf(&r.bytes);
    buf.open(QIODevice::WriteOnly);
    const bool png = fmt == QLatin1String("png");
    const bool saved = img.save(&buf, png ? "PNG" : "JPEG", png ? -1 : std::clamp(quality, 1, 100));
    buf.close();
    if (!saved || r.bytes.isEmpty()) {
        r.bytes.clear();
        r.error = QStringLiteral("encode_failed");
        return r;
    }
    r.ok = true;
    r.mimeType = png ? QStringLiteral("image/png") : QStringLiteral("image/jpeg");
    r.width = img.width();
    r.height = img.height();
    return r;
}

} // namespace FrameEncode

#endif // FRAMEENCODE_H
