#include "GradePictureLoader.h"

#include "gl/gstgradepicture.h"

#include <QImage>
#include <QImageReader>
#include <cstring>

static guint8 *load(const gchar *path, gint max, gint *w, gint *h)
{
    QImageReader r(QString::fromUtf8(path));
    r.setDecideFormatFromContent(true);
    r.setAutoTransform(true);
    const QSize size = r.size();
    const int longer = qMax(size.width(), size.height());
    // a drawing (SVG) has no pixels of its own: made large enough for a full frame
    const bool drawing = r.format().startsWith("svg");
    const int want = drawing ? qMin(2048, max) : qMin(longer, max);
    if (longer > 0 && want != longer) r.setScaledSize(size.scaled(want, want, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
    QImage img = r.read();
    if (img.isNull()) return nullptr;
    if (qMax(img.width(), img.height()) > max) img = img.scaled(max, max, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    img = img.convertToFormat(QImage::Format_RGBA8888);
    if (img.isNull()) return nullptr;
    const gsize row = gsize(img.width()) * 4;
    guint8 *px = static_cast<guint8 *>(g_try_malloc(row * gsize(img.height())));
    if (!px) return nullptr;
    for (int y = 0; y < img.height(); ++y) std::memcpy(px + row * gsize(y), img.constScanLine(y), row);
    *w = img.width();
    *h = img.height();
    return px;
}

void GradePictureLoader::install() { gcc_picture_set_loader(load); }
