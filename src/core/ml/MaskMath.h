#pragma once
#include <QByteArray>
#include <QImage>
#include <QList>
#include <QPoint>
#include <QPointF>
#include <QSize>
#include <vector>

// The arithmetic around the object mask networks (ObjectMask.h): pictures in,
// masks out, and which of several answers to take. No model and no GStreamer here.
namespace MaskMath {

// A part of the picture, in its pixels; may reach over the edge (black there).
struct Cut { double x = 0, y = 0, w = 0, h = 0; bool isNull() const { return w <= 0 || h <= 0; } };

// How sure the network is for every pixel (above 0 = belongs to the object), over the
// whole picture but at a working size.
struct Mask {
    int w = 0, h = 0;
    std::vector<float> v;
    bool at(int x, int y) const { return v[size_t(y) * size_t(w) + size_t(x)] > 0; }
    int area() const;
};

struct Click { double x = 0, y = 0; bool add = true; };        // 0..1 in the picture

QSize workSize(const QSize &picture);                          // at most 1280 on the long side

// [1, 3, ny, nx] f32, RGB, (value - mean) / dev. Smaller = averaged, larger = linear.
QByteArray pixels(const QImage &picture, const Cut &cut, int nx, int ny, const float mean[3], const float dev[3]);
inline QByteArray pixels(const QImage &picture, const Cut &cut, int n, const float mean[3], const float dev[3]) { return pixels(picture, cut, n, n, mean, dev); }

// The same place as n x n x 3 bytes, RGB; a mask (0..255, of any size, of the whole picture) as n x n bytes.
QByteArray rgb(const QImage &picture, const Cut &cut, int n);
QByteArray cutOut(const QImage &gray, const Cut &cut, const QSize &picture, int n);

// nx x ny values that cover `cut`, put into the picture.
Mask place(const float *values, int nx, int ny, const Cut &cut, const QSize &picture);
inline Mask place(const float *values, int n, const Cut &cut, const QSize &picture) { return place(values, n, n, cut, picture); }

// Fine edges (MaskEdges.h): the part of the picture around a mask of mw x mh bytes over `cut`, at
// the picture's own size (2048 at most), and what is known there: 1 = belongs to the object,
// 0 = does not, 0.5 = near the edge, the model has to say. Its tiles: where there is something to ask.
constexpr int kEdgeTile = 512;
struct EdgeArea { Cut cut; int w = 0, h = 0; std::vector<float> known; };
EdgeArea edgeArea(const QByteArray &mask, int mw, int mh, const Cut &cut, const QSize &picture);
QList<QPoint> edgeTiles(const EdgeArea &a);

// A square around the object, with room for it to move; null = there is no object.
// The one in use (`old`) stays while it still fits.
Cut around(const Mask &m, const QSize &picture, const Cut &old);

// The same for a mask of n x n bytes over `now`, while the object is followed: always in the
// middle, the size only changes when it has to. Null = there is no object.
Cut follow(const QByteArray &mask, int n, const Cut &now, const QSize &picture);
Cut wider(const Cut &c, const QSize &picture);                 // it is not seen: look further around

// Corners of the object, 0..1.
QList<QPointF> corners(const Mask &m);
// How well an answer fits: the clicks are right, and a further click only does what it
// says (add: nothing of the mask before is lost; take away: the rest stays as it was).
// like: `before` is not the answer to fewer clicks but what is looked for.
// Measured 2026-12-28 on five scenes: without it a further click now and then jumps to
// quite another object.
double score(const Mask &m, const QList<Click> &clicks, const Mask &before, bool like = false);

// Taking a part away. Mostly the network's own answer to the click is right: something that
// was too much goes, the rest stays. But it may leave the place in, or lose half of the
// object with it (heedsClick says no). Then it is asked what is at that place alone, and
// partToCut picks from its answers: a real part, not the whole thing, not what a + click
// marks; the one it is most certain of. -1 = none.
bool heedsClick(const Mask &m, const Mask &before, const Click &away);
int partToCut(const QList<Mask> &parts, const QList<float> &certain, const Mask &before, const QList<Click> &clicks);
void cutAway(Mask *m, const Mask &part);                       // without the thin rests along its edge

void join(Mask *m, const Mask &with);

std::vector<float> certainty(const QByteArray &gray);          // 0..255 -> what gray() was made of
Mask fromGray(const QImage &gray);
QImage gray(const Mask &m);                                    // 0..255, soft at the edge
// A finished mask (0..1) in colour with its outline.
QImage coloured(const Mask &m, bool invert, QRgb tint = qRgb(40, 200, 255));

} // namespace MaskMath
