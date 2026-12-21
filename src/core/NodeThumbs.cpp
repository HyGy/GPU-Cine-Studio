#include "NodeThumbs.h"
#include "ColourMatte.h"

#include <QMutexLocker>
#include <cstdlib>

namespace NodeThumbs {

namespace {

QMutex g_mutex;
QHash<QString, Atlas> g_atlases;
QHash<QString, int> g_revs;      // survives clear(): revisions never repeat
QHash<QString, QHash<QString, QVariantMap>> g_keys;   // clip -> node -> {input, q, windows}

QImage cellOf(const Atlas &a, int i)
{
    if (i < 0 || a.columns <= 0) return QImage();
    const int x = (i % a.columns) * a.cellW, y = (i / a.columns) * a.cellH;
    return a.image.copy(x, y, a.cellW, a.cellH);
}

class Provider : public QQuickImageProvider
{
public:
    Provider() : QQuickImageProvider(QQuickImageProvider::Image) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override
    {
        // <clipId>/<nodeId>/<rev>; clip ids may not contain '/', node ids neither
        const QStringList parts = id.split(QLatin1Char('/'));
        QImage img;
        if (parts.size() >= 2) img = shownCell(parts[0], parts[1]);
        if (img.isNull()) {
            img = QImage(16, 9, QImage::Format_RGBA8888);
            img.fill(Qt::black);
        }
        if (size) *size = img.size();
        if (requestedSize.isValid() && requestedSize != img.size())
            img = img.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        return img;
    }
};

} // namespace

int store(const QString &clipId, Atlas atlas)
{
    QMutexLocker l(&g_mutex);
    atlas.rev = ++g_revs[clipId];
    g_atlases.insert(clipId, std::move(atlas));
    return g_revs.value(clipId);
}

void clear(const QString &clipId)
{
    QMutexLocker l(&g_mutex);
    g_atlases.remove(clipId);
}

QImage cell(const QString &clipId, const QString &nodeId)
{
    QMutexLocker l(&g_mutex);
    auto it = g_atlases.constFind(clipId);
    if (it == g_atlases.constEnd()) return QImage();
    // A corrector with a LUT is two graph nodes (ClipEffects::gradeGraphJson):
    // its picture is the LUT node's output ("<id>~lut"), when there is one.
    int i = it->ids.indexOf(nodeId + QStringLiteral("~lut"));
    if (i < 0) i = it->ids.indexOf(nodeId);
    return cellOf(*it, i);
}

void setKeys(const QString &clipId, const QVariantList &keys)
{
    QHash<QString, QVariantMap> m;
    for (const QVariant &k : keys) {
        const QVariantMap e = k.toMap();
        const QString node = e.value("node").toString();
        if (!node.isEmpty()) m.insert(node, e);
    }
    QMutexLocker l(&g_mutex);
    if (m.isEmpty()) g_keys.remove(clipId);
    else g_keys.insert(clipId, m);
}

QImage shownCell(const QString &clipId, const QString &nodeId)
{
    QVariantMap key;
    {
        QMutexLocker l(&g_mutex);
        key = g_keys.value(clipId).value(nodeId);
    }
    const QImage out = cell(clipId, nodeId);
    if (key.isEmpty() || out.isNull()) return out;
    QImage in = cell(clipId, key.value("input").toString());
    if (in.isNull() || in.size() != out.size()) in = cell(clipId, QStringLiteral("src"));
    if (in.isNull() || in.size() != out.size()) return out;
    return ColourMatte::keyedThumb(in, out, key.value("q").toMap(), key.value("windows").toList());
}

QVariantMap info(const QString &clipId)
{
    Atlas a;
    {
        QMutexLocker l(&g_mutex);
        auto it = g_atlases.constFind(clipId);
        if (it == g_atlases.constEnd()) return {};
        a = *it;
    }
    QVariantMap cells;
    for (int i = 0; i < a.ids.size(); ++i) {
        const QImage c = cellOf(a, i);
        double r = 0, g = 0, b = 0, ch = 0;
        for (int y = 0; y < c.height(); ++y) {
            const uchar *p = c.constScanLine(y);
            for (int x = 0; x < c.width(); ++x, p += 4) {
                r += p[0]; g += p[1]; b += p[2];
                ch += std::abs(p[0] - p[1]) + std::abs(p[1] - p[2]);
            }
        }
        const double n = qMax(1, c.width() * c.height());
        cells.insert(a.ids[i], QVariantMap{{"r", r / n}, {"g", g / n}, {"b", b / n}, {"chroma", ch / n}});
    }
    return QVariantMap{{"rev", a.rev}, {"pts", double(a.pts)}, {"ids", a.ids},
                       {"cellW", a.cellW}, {"cellH", a.cellH}, {"cells", cells}};
}

QQuickImageProvider *createProvider()
{
    return new Provider();
}

}
