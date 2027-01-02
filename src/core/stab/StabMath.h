#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// The arithmetic of stabilising, without Qt and without files (Stabiliser.h does the rest).
//
// From matches between pictures (the optical flow) and the distances of a depth model it finds how the
// camera turned and where it was, several times within a picture (the sensor is read row by row), then a
// smooth way for it, and for every place of the new picture where it lies in the recorded one. All of it
// in points of the small analysed picture, so the result fits every size of the recording.
namespace Stab {

struct Vec { double x = 0, y = 0, z = 0; };
struct Quat { double w = 1, x = 0, y = 0, z = 0; };

// A fisheye lens: r = f * (a + k1 a^3 + k2 a^5 + k3 a^7 + k4 a^9), a = the angle from the middle.
class Lens
{
public:
    Lens() : Lens(700, {}, 0, 0) {}
    Lens(double f, const std::array<double, 4> &k, double cx, double cy);
    Vec ray(double x, double y) const;              // of length 1
    void point(const Vec &v, double *x, double *y) const;
    double f() const { return m_f; }
    double cx() const { return m_cx; }
    double cy() const { return m_cy; }
    const std::array<double, 4> &k() const { return m_k; }
private:
    double m_f, m_cx, m_cy;
    std::array<double, 4> m_k;
    std::vector<double> m_r;                        // of evenly spaced angles, always growing
};

struct Match { float x1, y1, x2, y2; int a, b; };   // the same thing in the pictures a and b

// One over the distance, in heights of the camera over the ground; a value every `cell` points.
struct Depth {
    int w = 0, h = 0, cell = 8;
    std::vector<std::vector<float>> of;             // of each picture
    float at(int picture, double x, double y) const;
};

constexpr int kKnots = 4;                           // places and turnings within a picture

struct Motion {
    int pictures = 0, width = 0, height = 0;        // of the analysis
    double readout = 0;                             // how long the rows are read, in pictures
    Lens lens;
    std::vector<Quat> turn;                         // pictures * kKnots + kKnots
    std::vector<Vec> place;
    Depth depth;                                    // smoothed: no tearing at outlines
};

using Stop = std::function<bool()>;

// What the depth model said (any unit, one over the distance) -> heights of the camera, from the ground in
// the lower middle of the picture.
void scaleDepth(Depth *d, const Lens &lens, int width, int height);

// The read-out (and with `lensToo` the lens) that explains the matches best. matches: of pictures 0..n-1.
double findReadout(const std::vector<Match> &matches, int pictures, int width, int height, Lens *lens, bool lensToo, const Stop &stop);

// turn, place and the distances the motion shows. m: pictures, width, height, readout, lens and depth are set.
// left: the typical error in points. At the end there is a value of the distance every second place only. false = stopped or no matches.
bool solve(Motion *m, const std::vector<Match> &matches, double *left, const Stop &stop, const std::function<void(double)> &progress);

struct Wish {
    double fps = 25;
    double smoothing = .8;                          // s
    double zoom = 1.4;
    double bounce = .5;                             // 0..1, how much of the camera's own jumping goes
};

// The calm way: for each picture the turning of the new camera and its place.
struct Way {
    Wish wish;
    std::vector<Quat> turn;
    std::vector<Vec> place;
    int tight = 0;                                  // pictures in which the smoothing had to give way to the edge
    int empty = 0;                                  // pictures with an empty edge all the same
};
bool smooth(const Motion &m, const Wish &wish, double aspect, Way *to, const Stop &stop);

// For the new picture of width x height the places in the recorded one (in points of the analysis), at every
// `step`-th point: (width / step + 2) * (height / step + 2) pairs.
std::vector<float> map(const Motion &m, const Way &way, int picture, int width, int height, int step);

// The new picture (4 bytes a point) from the recorded one.
void draw(const uint8_t *from, int fw, int fh, int fstride, uint8_t *to, int width, int height, int stride,
          const std::vector<float> &map, int step, double scale, int threads);

void parallel(int n, int threads, const std::function<void(int)> &fn);

} // namespace Stab
