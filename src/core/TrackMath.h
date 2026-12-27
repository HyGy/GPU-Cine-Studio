#ifndef TRACKMATH_H
#define TRACKMATH_H

#include <random>
#include <vector>

// Following a part of the picture from frame to frame (the Colour tab's window
// tracker): corner points inside a region are followed with the pyramidal
// Lucas-Kanade method, and the movement most of them agree on (position, size,
// rotation) is the region's. No Qt, no GStreamer.
namespace TrackMath {

struct Pt { double x = 0, y = 0; };

// Pixels, brightness 0..255.
struct Gray {
    int w = 0, h = 0;
    std::vector<float> p;
    float at(int x, int y) const { return p[size_t(y) * size_t(w) + size_t(x)]; }
};

// q = scale * rotation(angle) * p + (x, y); pixels, y down, angle in radians clockwise.
struct Move {
    double x = 0, y = 0, scale = 1, angle = 0;
    Pt apply(Pt p) const;
    Pt undo(Pt q) const;
};

class Tracker
{
public:
    struct Options { bool zoom = true, rotate = true; int maxPoints = 150; };

    // The region (a closed polygon in pixels) on the first frame.
    // false: there is nothing in it that could be followed.
    bool start(Gray first, std::vector<Pt> region, Options o);
    // The next frame. false: lost, move() stays at the last good one.
    bool next(Gray frame);
    const Move &move() const { return m_move; }      // first frame -> the present one
    int points() const { return int(m_pts.size()); }

private:
    struct Point { Pt ref, now; };
    using Pyramid = std::vector<Gray>;
    static Pyramid pyramid(Gray g);
    static bool follow(const Pyramid &a, const Pyramid &b, Pt p, Pt *q);
    void detect();
    bool fit(const std::vector<Point> &pts, Move *out, std::vector<char> *inlier);

    Options m_o;
    Pyramid m_prev;
    std::vector<Pt> m_region;
    std::vector<Point> m_pts;
    Move m_move;
    size_t m_wanted = 0;
    std::mt19937 m_rng{1};           // the same picture gives the same track
};

} // namespace TrackMath

#endif
