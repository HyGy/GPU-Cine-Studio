#pragma once
#include <QByteArray>
#include <QImage>
#include <QList>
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

// [1, 3, n, n] f32, RGB, (value - mean) / dev. Smaller = averaged, larger = linear.
QByteArray pixels(const QImage &picture, const Cut &cut, int n, const float mean[3], const float dev[3]);

// n x n values that cover `cut`, put into the picture.
Mask place(const float *values, int n, const Cut &cut, const QSize &picture);

// A square around the object, with room for it to move; null = there is no object.
// The one in use (`old`) stays while it still fits.
Cut around(const Mask &m, const QSize &picture, const Cut &old);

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

QImage gray(const Mask &m);                                    // 0..255, soft at the edge
// The mask in colour with its outline. grow in 1/1000 of the picture's height, soft 0..100.
QImage overlay(const QImage &gray, double grow, double soft, bool invert);

} // namespace MaskMath
