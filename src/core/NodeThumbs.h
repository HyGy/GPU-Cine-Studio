#ifndef NODETHUMBS_H
#define NODETHUMBS_H

#include <QHash>
#include <QImage>
#include <QMutex>
#include <QQuickImageProvider>
#include <QString>
#include <QStringList>
#include <QVariantMap>

// Node thumbnails of the Colour tab's grade graph (one small picture per
// node output + the source), as posted by gccgradegraph / gcsgradegraph
// ("gcs-node-thumbs" element message, src/core/gl/gstgradegraphcommon.h) and
// forwarded by TimelineEngine on the GUI thread. Process-wide store (the
// QML image provider exists before any TimelineEngine):
//   image://nodethumb/<clipId>/<nodeId>/<rev>     (nodeId "src" = source)
// <rev> only defeats QML's image cache; the newest atlas is always served.
namespace NodeThumbs {

struct Atlas {
    QStringList ids;        // "src", then the nodes on the evaluated path
    QImage image;           // RGBA8888, cells of cellW x cellH, `columns` per row
    int cellW = 0, cellH = 0, columns = 1;
    quint64 pts = 0;
    int rev = 0;
};

// Stores a clip's newest atlas; returns its revision (1, 2, ...).
int store(const QString &clipId, Atlas atlas);
void clear(const QString &clipId);
// One cell (null image when unknown).
QImage cell(const QString &clipId, const QString &nodeId);
// Nodes whose thumbnail shows their qualifier / window selection (Resolve):
// keys = [{node, input, q, windows}], the matte is computed on the INPUT
// node's cell ("src" when it has none), the node's own cell is shown in
// colour where selected, mid grey elsewhere. Replaces the clip's keys.
void setKeys(const QString &clipId, const QVariantList &keys);
// The cell as served: keyed when the node has a key.
QImage shownCell(const QString &clipId, const QString &nodeId);
// Test seam: {rev, pts, ids, cellW, cellH, cells: {id: {r, g, b, chroma}}}
// (mean 0..255 per channel, chroma = mean |r-g| + |g-b|); {} when none.
QVariantMap info(const QString &clipId);

QQuickImageProvider *createProvider();

}

#endif // NODETHUMBS_H
