#include "ScopeEngine.h"
#include "TimelineEngine.h"

#include <QThreadPool>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr int kMaxOutW = 1024, kMaxOutH = 512, kMaxSquare = 512;

inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
inline float clamp1(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }

// Count -> 0..1: log mapping against a "dense" reference count, a gamma lift
// and the user's brightness. Fractional counts (blurred / interpolated
// bins) fade out smoothly instead of switching on at 1. Table driven (a log
// and a pow per bin would dominate the compute time).
struct ShadeLut {
    static constexpr int N = 2048;
    float ref = 1.f, gain = 1.f, scale = 0.f;
    float v[N + 2];
    // linear = true: trace curve (waveform/parade): any sample is a dim speckle,
    // dense bins climb to full intensity at `ref` (a power law, no log: sparse
    // traces stay dim and only the dense core goes to white, like Resolve)
    ShadeLut(float ref_, float gain_, bool linear = false, float gamma = 0.85f, float floor_ = 0.05f) : ref(ref_), gain(gain_), scale(float(N) / ref_)
    {
        const float lr = std::log1p(ref_);
        for (int i = 0; i <= N + 1; ++i) {
            const float c = float(i) / scale;
            if (linear) v[i] = i == 0 ? 0.f : floor_ + (1.f - floor_) * std::pow(std::min(1.f, c / ref_), gamma);
            else v[i] = std::pow(std::min(1.f, std::log1p(c) / lr), 0.85f) * 1.0f;
        }
    }
    inline float operator()(float count) const
    {
        if (count <= 0.f) return 0.f;
        const float f = count * scale;
        if (f >= float(N)) return clamp1(v[N] * gain);
        const int i = int(f);
        return clamp1((v[i] + (v[i + 1] - v[i]) * (f - float(i))) * gain);
    }
};

// Separable box blur (radius r, edge-clamped) of a w x h float plane.
void boxBlur(std::vector<float> &p, int w, int h, int r)
{
    if (r < 1) return;
    std::vector<float> tmp(p.size());
    const float inv = 1.f / float(2 * r + 1);
    for (int y = 0; y < h; ++y) {
        const float *in = &p[size_t(y) * w];
        float *out = &tmp[size_t(y) * w];
        float acc = 0;
        for (int k = -r; k <= r; ++k) acc += in[std::clamp(k, 0, w - 1)];
        for (int x = 0; x < w; ++x) {
            out[x] = acc * inv;
            acc += in[std::min(w - 1, x + r + 1)] - in[std::max(0, x - r)];
        }
    }
    for (int x = 0; x < w; ++x) {
        float acc = 0;
        for (int k = -r; k <= r; ++k) acc += tmp[size_t(std::clamp(k, 0, h - 1)) * w + x];
        for (int y = 0; y < h; ++y) {
            p[size_t(y) * w + x] = acc * inv;
            acc += tmp[size_t(std::min(h - 1, y + r + 1)) * w + x] - tmp[size_t(std::max(0, y - r)) * w + x];
        }
    }
}

// Per-column level histograms (cols x 256 counts) -> shaded intensity plane
// cols x H (level 255 at the top). Crisp: every bin is binned at full panel
// resolution, nearest level per row (no vertical or horizontal smoothing).
std::vector<float> tracePlane(const unsigned *cnt0, int cols, int H, float ref, float gain, const std::vector<float> &colScale, float gamma = 0.85f, float floor_ = 0.05f)
{
    const ShadeLut shade(ref, gain, true, gamma, floor_);
    std::vector<float> pl(size_t(cols) * H);
    // 8-bit sources (limited range expanded, 4:2:0) leave empty or double-filled levels that
    // would show as stripes: a [1 2 1] smoothing across the levels fills them (10-bit in Resolve)
    std::vector<float> sm(size_t(cols) * 256);
    for (int x = 0; x < cols; ++x) {
        const unsigned *c = cnt0 + size_t(x) * 256;
        float *o = &sm[size_t(x) * 256];
        const float k = 0.25f * colScale[size_t(x)];      // bins of 2 and 3 source columns alike
        for (int v = 0; v < 256; ++v)
            o[v] = float(c[v] * 2 + c[v > 0 ? v - 1 : 0] + c[v < 255 ? v + 1 : 255]) * k;
    }
    const float *cnt = sm.data();
    for (int y = 0; y < H; ++y) {
        // the row covers the level interval [lo, hi) (level v = [v, v+1)): no row stays empty
        // and there are no stripes (levels are interpolated between their centres)
        const float lo = float(H - 1 - y) * 256.f / float(H), hi = lo + 256.f / float(H);
        float *row = &pl[size_t(y) * cols];
        if (hi - lo >= 1.f) {                  // more levels than rows: the strongest level wins
            const int v0 = std::clamp(int(lo), 0, 255), v1 = std::clamp(int(std::ceil(hi)) - 1, 0, 255);
            for (int x = 0; x < cols; ++x) {
                float m = 0;
                for (int v = v0; v <= v1; ++v) m = std::max(m, cnt[size_t(x) * 256 + v]);
                row[x] = shade(m);
            }
        } else {                                // more rows than levels: interpolate level centres
            const float u = std::clamp((lo + hi) * 0.5f - 0.5f, 0.f, 255.f);
            const int i = std::min(254, int(u));
            const float fr = u - float(i);
            for (int x = 0; x < cols; ++x) {
                const float *c = cnt + size_t(x) * 256 + i;
                row[x] = shade(c[0] * (1.f - fr) + c[1] * fr);
            }
        }
    }
    return pl;
}

// Density -> colour like Resolve: low density is the dim channel colour,
// high density desaturates towards white. `s` is the shaded density 0..1;
// returns the channel's own value, `spill` is added to the other two.
inline float toneMain(float s) { return std::pow(s, 0.7f); }
inline float toneSpill(float s, float top = 0.45f) { const float m = std::pow(s, 0.7f); return 0.32f * m + top * std::pow(m, 8.f); }

// Vectorscope / CIE: density bins with the summed colour of their pixels ->
// image whose points show the average colour of the pixels landing there.
QImage colourScatter(const std::vector<unsigned> &cnt, const std::vector<unsigned> &sr,
                     const std::vector<unsigned> &sg, const std::vector<unsigned> &sb,
                     int S, float ref, float gain)
{
    const ShadeLut shade(ref, gain);
    const size_t n = size_t(S) * S;
    std::vector<float> d(n), r(n), g(n), b(n);
    for (size_t i = 0; i < n; ++i) { d[i] = float(cnt[i]); r[i] = float(sr[i]); g[i] = float(sg[i]); b[i] = float(sb[i]); }
    
    for (auto *pl : {&d, &r, &g, &b}) boxBlur(*pl, S, S, 1);     // one light 3x3 pass: fills the 8-bit chroma lattice
    QImage img(S, S, QImage::Format_RGB32);
    img.fill(Qt::black);
    for (int y = 0; y < S; ++y) {
        auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < S; ++x) {
            const size_t i = size_t(y) * S + x;
            if (d[i] < 1e-3f) continue;
            const float s = shade(d[i] * 1.2f);
            if (s <= 0.003f) continue;
            float cr = r[i] / d[i], cg = g[i] / d[i], cb = b[i] / d[i];
            const float mx = std::max(1.f, std::max(cr, std::max(cg, cb)));
            cr = cr / mx; cg = cg / mx; cb = cb / mx;           // pure hue, full value
            line[x] = qRgb(clamp255(int(cr * s * 255.f + 0.5f)), clamp255(int(cg * s * 255.f + 0.5f)),
                           clamp255(int(cb * s * 255.f + 0.5f)));
        }
    }
    return img;
}

class ScopeProvider : public QQuickImageProvider
{
public:
    explicit ScopeProvider(std::shared_ptr<ScopeEngine::Shared> s)
        : QQuickImageProvider(QQuickImageProvider::Image), m_shared(std::move(s)) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        const QString kind = id.section(QLatin1Char('/'), 0, 0);
        QImage img;
        {
            QMutexLocker l(&m_shared->mutex);
            const auto &r = m_shared->result;
            if (kind == QLatin1String("waveform")) img = r.waveform;
            else if (kind == QLatin1String("parade")) img = r.parade;
            else if (kind == QLatin1String("vectorscope")) img = r.vectorscope;
            else if (kind == QLatin1String("histogram")) img = r.histogram;
            else if (kind == QLatin1String("cie")) img = r.cie;
        }
        if (img.isNull()) {                      // nothing yet: a black 1x1
            img = QImage(1, 1, QImage::Format_RGB32);
            img.fill(Qt::black);
        }
        if (size) *size = img.size();
        return img;
    }
private:
    std::shared_ptr<ScopeEngine::Shared> m_shared;
};

} // namespace

ScopeEngine::Result ScopeEngine::compute(const QImage &src, double gainD, QSize view, int vectorZoom)
{
    return compute(src, gainD, view, vectorZoom, ParadeOpts());
}

ScopeEngine::Result ScopeEngine::compute(const QImage &src, double gainD, QSize view, int vectorZoom, const ParadeOpts &po)
{
    Result res;
    if (src.isNull() || src.format() != QImage::Format_RGBA8888) return res;
    const int SW = src.width(), SH = src.height();
    if (SW < 2 || SH < 2) return res;
    const float gain = float(gainD);
    const int outW = std::clamp(view.width(), 96, kMaxOutW), outH = std::clamp(view.height(), 64, kMaxOutH);
    const int BW = std::min(outW, SW);                     // waveform columns
    // parade: RGB 3 panels, YRGB 4, YCbCr 3; each panel's trace is half its width, centred (Resolve)
    static const int chanSets[3][4] = {{0, 1, 2, -1}, {3, 0, 1, 2}, {3, 4, 5, -1}};   // 0 R 1 G 2 B 3 Y 4 Cb 5 Cr
    const int pmode = std::clamp(po.mode, 0, 2);
    const int *cs = chanSets[pmode];
    const int nP = pmode == 1 ? 4 : 3;
    const int gap = std::max(2, outW / 100);                    // black gap between parade panels
    const int PW = std::max(6, (outW - (nP - 1) * gap) / nP);   // parade panel width
    const int PBW = std::max(1, std::min(PW / 2, SW));          // parade trace columns per panel
    const int S = std::clamp(std::min(view.width(), view.height()), 128, kMaxSquare);   // vectorscope / CIE bins
    res.paradeGap = gap;
    res.paradePanels = nP;
    res.paradeTrace = PBW;
    res.width = SW;
    res.height = SH;

    std::vector<unsigned> wfc(size_t(3) * BW * 256, 0), pr(size_t(nP) * PBW * 256, 0);
    // YCbCr parade: the Y trace is drawn in the picture's own colours (Resolve) - the summed R G B of
    // the pixels in each (column, level) bin
    const bool ySums = pmode == 2 && po.colorize;
    std::vector<float> ys(ySums ? size_t(3) * PBW * 256 : 0, 0.f);
    std::vector<unsigned> vs(size_t(S) * S, 0), vr(vs), vg(vs), vb(vs);
    std::vector<unsigned> cie(vs), cr_(vs), cg_(vs), cb_(vs);
    unsigned hist[3 * 256] = {};
    // R'G'B' (Rec.709 primaries, 2.4 power) -> linear, per 8-bit code
    static const std::vector<float> lin = [] {
        std::vector<float> t(256);
        for (int i = 0; i < 256; ++i) t[size_t(i)] = float(std::pow(i / 255.0, 2.4));
        return t;
    }();
    std::vector<int> colW(size_t(SW), 0), colP(size_t(SW), 0);
    for (int x = 0; x < SW; ++x) {
        colW[size_t(x)] = int(qint64(x) * BW / SW);
        colP[size_t(x)] = int(qint64(x) * PBW / SW);
    }
    std::vector<float> scW(size_t(BW), 1.f), scP(size_t(PBW), 1.f);
    {
        std::vector<int> nW(size_t(BW), 0), nP(size_t(PBW), 0);
        for (int x = 0; x < SW; ++x) { nW[size_t(colW[size_t(x)])]++; nP[size_t(colP[size_t(x)])]++; }
        for (int i = 0; i < BW; ++i) scW[size_t(i)] = nW[size_t(i)] ? float(SW) / BW / nW[size_t(i)] : 1.f;
        for (int i = 0; i < PBW; ++i) scP[size_t(i)] = nP[size_t(i)] ? float(SW) / PBW / nP[size_t(i)] : 1.f;
    }
    // 1: every pixel -> waveform, parade and histogram
    for (int y = 0; y < SH; ++y) {
        const uchar *row = src.constScanLine(y);
        for (int x = 0; x < SW; ++x) {
            const uchar *p = row + size_t(x) * 4;
            const int r = p[0], g = p[1], b = p[2];
            const size_t cw = size_t(colW[size_t(x)]) * 256, cp = size_t(colP[size_t(x)]) * 256;
            wfc[cw + r]++; wfc[size_t(BW) * 256 + cw + g]++; wfc[size_t(2 * BW) * 256 + cw + b]++;
            if (pmode == 0) {
                pr[cp + r]++; pr[size_t(PBW) * 256 + cp + g]++; pr[size_t(2 * PBW) * 256 + cp + b]++;
            } else {
                const float yy = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                const int v6[6] = {r, g, b, clamp255(int(yy + 0.5f)), clamp255(int(127.5f + (b - yy) / 1.8556f + 0.5f)),
                                   clamp255(int(127.5f + (r - yy) / 1.5748f + 0.5f))};
                for (int k = 0; k < nP; ++k) pr[size_t(k) * PBW * 256 + cp + v6[cs[k]]]++;
                if (ySums) {
                    const size_t yi = (cp + size_t(v6[3])) * 3;
                    ys[yi] += float(r); ys[yi + 1] += float(g); ys[yi + 2] += float(b);
                }
            }
            hist[r]++; hist[256 + g]++; hist[512 + b]++;
        }
    }
    // 2: vectorscope + CIE on a sub-sampled grid (statistics: 1..3 px step)
    const int sub = std::max(1, SW / 1000);
    const double vz = vectorZoom == 2 ? 2.0 : 1.0;
    double N = 0;
    for (int y = sub / 2; y < SH; y += sub) {
        const uchar *row = src.constScanLine(y);
        for (int x = sub / 2; x < SW; x += sub) {
            const uchar *p = row + size_t(x) * 4;
            const int r = p[0], g = p[1], b = p[2];
            N += 1;
            const double Y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            // Rec.709 Cb/Cr in [-0.5, 0.5] -> bins (full chroma range = image edge)
            const double cb = (b - Y) / 1.8556 / 255.0, cr = (r - Y) / 1.5748 / 255.0;
            // the circle is 1/0.78 of full chroma, like Resolve (75% bars land at ~0.6 of the radius)
            // (2x zoom: points beyond the edge are dropped, not piled up on it)
            const double vk = 0.78 * vz;
            const int ux = int(std::floor((0.5 + cb * vk) * S)), uy = int(std::floor((0.5 - cr * vk) * S));
            if (ux >= 0 && ux < S && uy >= 0 && uy < S) {
                const size_t vi = size_t(uy) * S + ux;
                vs[vi]++; vr[vi] += r; vg[vi] += g; vb[vi] += b;
            }
            const double rl = lin[size_t(r)], gl = lin[size_t(g)], bl = lin[size_t(b)];
            const double X = 0.4124 * rl + 0.3576 * gl + 0.1805 * bl;
            const double Yl = 0.2126 * rl + 0.7152 * gl + 0.0722 * bl;
            const double Z = 0.0193 * rl + 0.1192 * gl + 0.9505 * bl;
            const double sum = X + Yl + Z;
            if (sum > 1e-4) {
                const int cx = int(X / sum / 0.9 * S), cy = int(Yl / sum / 0.9 * S);
                if (cx >= 0 && cx < S && cy >= 0 && cy < S) {
                    const size_t ci = size_t(S - 1 - cy) * S + cx;
                    cie[ci]++; cr_[ci] += r; cg_[ci] += g; cb_[ci] += b;
                }
            }
        }
    }

    // waveform: x = picture column, y = level (255 at the top); R, G and B
    // traces overlaid additively (white where they coincide)
    {
        // sparse traces dim, only the dense core bright (gamma 1.6, saturating at 1/60 of the
        // column's pixels per level): less haze, measured against a Resolve frame of the same clip
        const float ref = std::max(16.f, float(SH) * float(SW) / float(BW) / 60.f);
        std::vector<float> pl[3];
        for (int c = 0; c < 3; ++c) pl[c] = tracePlane(&wfc[size_t(c) * BW * 256], BW, outH, ref, gain, scW, 1.6f, 0.f);
        QImage img(BW, outH, QImage::Format_RGB32);
        for (int y = 0; y < outH; ++y) {
            auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            for (int x = 0; x < BW; ++x) {
                const size_t i = size_t(y) * BW + x;
                const float r = pl[0][i], g = pl[1][i], b = pl[2][i];
                const float sr = 0.7f * toneSpill(r), sg = 0.7f * toneSpill(g), sb = 0.7f * toneSpill(b);
                line[x] = qRgb(clamp255(int(clamp1(toneMain(r) + sg + sb) * 255.f + 0.5f)),
                               clamp255(int(clamp1(toneMain(g) + sr + sb) * 255.f + 0.5f)),
                               clamp255(int(clamp1(toneMain(b) + sr + sg) * 255.f + 0.5f)));
            }
        }
        res.waveform = img;
    }
    // parade: panels side by side (RGB / YRGB / YCbCr), the trace of each centred in its panel
    {
        // tone measured against a Resolve parade of the same frame (lit share, mean, densest-core spill)
        const float ref = std::max(16.f, float(SH) * float(SW) / float(PBW) / 110.f);
        const float pg = float(std::clamp(po.level, 0.0, 1.0));
        const float pgain = gain * (pg <= 0.5f ? pg * 2.f : 1.f + (pg - 0.5f) * 4.f);   // 0 black, 0.5 = 1, 1 = 3
        QImage img(PW * nP + (nP - 1) * gap, outH, QImage::Format_RGB32);
        img.fill(Qt::black);
        for (int k = 0; k < nP; ++k) {
            const int ch = cs[k];
            const std::vector<float> pl = tracePlane(&pr[size_t(k) * PBW * 256], PBW, outH, ref, pgain, scP, 1.0f, 0.02f);
            // channel colour mask: R G B, Y white, Cb blue, Cr red; Colorize off: all white
            const bool mr = !po.colorize || ch == 0 || ch == 3 || ch == 5, mg = !po.colorize || ch == 1 || ch == 3,
                       mb = !po.colorize || ch == 2 || ch == 3 || ch == 4;
            const bool white = !po.colorize || ch == 3;
            const int px0 = k * (PW + gap), tx0 = px0 + (PW - PBW) / 2;
            // YCbCr (Resolve): Y in the picture's colours, Cb blue above the middle / yellow below,
            // Cr red-pink above / cyan-teal below, the tint growing with the distance from the middle
            const bool ycc = pmode == 2 && po.colorize;
            for (int y = 0; y < outH; ++y) {
                auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
                const float lev = 255.f * (1.f - float(y) / float(std::max(1, outH - 1)));   // the row's level 0..255
                for (int x = 0; x < PBW; ++x) {
                    const float s = pl[size_t(y) * PBW + x];
                    if (s <= 0.f) continue;
                    if (ycc) {
                        const float m = toneMain(s);
                        float tr = 1.f, tg = 1.f, tb = 1.f;
                        if (ch == 3) {
                            const int v = std::clamp(int(lev + 0.5f), 0, 255);
                            const size_t yi = ((size_t(x)) * 256 + size_t(v)) * 3;
                            const float sr = ys[yi], sg = ys[yi + 1], sb = ys[yi + 2];
                            const float mx = std::max({sr, sg, sb});
                            if (mx > 0.f) { tr = 0.3f + 0.7f * sr / mx; tg = 0.3f + 0.7f * sg / mx; tb = 0.3f + 0.7f * sb / mx; }
                        } else {
                            const float d = std::min(1.f, std::fabs(lev - 127.5f) / 64.f);
                            const bool up = lev > 127.5f;
                            const float cr = ch == 4 ? (up ? 0.40f : 1.00f) : (up ? 1.00f : 0.25f);
                            const float cg = ch == 4 ? (up ? 0.45f : 0.95f) : (up ? 0.50f : 0.95f);
                            const float cb = ch == 4 ? (up ? 1.00f : 0.35f) : (up ? 0.75f : 0.80f);
                            tr = 1.f + (cr - 1.f) * d; tg = 1.f + (cg - 1.f) * d; tb = 1.f + (cb - 1.f) * d;
                        }
                        line[tx0 + x] = qRgb(clamp255(int(m * tr * 255.f + 0.5f)), clamp255(int(m * tg * 255.f + 0.5f)),
                                             clamp255(int(m * tb * 255.f + 0.5f)));
                        continue;
                    }
                    const float m = toneMain(s), lo = white ? m : toneSpill(s, 0.38f);   // dense cores go white (Resolve, test-pattern compare)
                    line[tx0 + x] = qRgb(clamp255(int((mr ? m : lo) * 255.f + 0.5f)), clamp255(int((mg ? m : lo) * 255.f + 0.5f)),
                                         clamp255(int((mb ? m : lo) * 255.f + 0.5f)));
                }
            }
            if (po.extents) {
                // Extents (Resolve): the trace's envelope as a thin dim outline - each column's lowest and
                // highest level, joined column to column, with vertical edges at the trace's both ends
                const int e = 52;                        // faint, as in Resolve
                auto lvlY = [&](int v) { return std::clamp(int(float(255 - v) * float(outH - 1) / 255.f + 0.5f), 0, outH - 1); };
                auto plot = [&](int x, int y0, int y1) {
                    if (y0 > y1) std::swap(y0, y1);
                    for (int y = y0; y <= y1; ++y) {
                        auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
                        const QRgb cur = line[tx0 + x];
                        line[tx0 + x] = qRgb(std::max(qRed(cur), e), std::max(qGreen(cur), e), std::max(qBlue(cur), e));
                    }
                };
                int pLo = -1, pHi = -1, firstX = -1, lastX = -1;
                for (int x = 0; x < PBW; ++x) {
                    const unsigned *c = &pr[(size_t(k) * PBW + x) * 256];
                    int lo = -1, hi = -1;
                    for (int v = 0; v < 256; ++v) if (c[v]) { if (lo < 0) lo = v; hi = v; }
                    if (lo < 0) { pLo = pHi = -1; continue; }
                    const int yl = lvlY(lo), yh = lvlY(hi);
                    plot(x, yl, pLo >= 0 ? pLo : yl);
                    plot(x, yh, pHi >= 0 ? pHi : yh);
                    if (firstX < 0) { firstX = x; plot(x, yl, yh); }
                    lastX = x; pLo = yl; pHi = yh;
                }
                if (lastX >= 0 && pLo >= 0) plot(lastX, pLo, pHi);
            }
        }
        // the 0 baseline: light across the whole plot with Extents off (Resolve); Extents on leaves the
        // plain graticule line
        if (!po.extents) {
            auto *line = reinterpret_cast<QRgb *>(img.scanLine(outH - 1));
            for (int x = 0; x < img.width(); ++x)
                line[x] = qRgb(std::max(qRed(line[x]), 225), std::max(qGreen(line[x]), 225), std::max(qBlue(line[x]), 215));
        }
        res.parade = img;
    }
    res.vectorscope = colourScatter(vs, vr, vg, vb, S, std::max(4.f, float(N) / (float(S) * S / 16.f)), gain);
    res.cie = colourScatter(cie, cr_, cg_, cb_, S, std::max(4.f, float(N) / (float(S) * S / 16.f)), gain);
    // histogram data: three lanes, each normalised to its own peak (the 0 / 255 spikes excluded)
    res.hist.assign(3 * 256, 0.f);
    for (int c = 0; c < 3; ++c) {
        // 8-bit sources with a range expansion leave a comb of empty bins: smooth [1 2 1], twice
        float h[256];
        for (int v = 0; v < 256; ++v) h[v] = float(hist[c * 256 + v]);
        for (int pass = 0; pass < 2; ++pass) {
            float t[256];
            for (int v = 1; v < 255; ++v) t[v] = (h[v - 1] + 2.f * h[v] + h[v + 1]) * 0.25f;
            for (int v = 1; v < 255; ++v) h[v] = t[v];
        }
        for (int v = 0; v < 256; ++v) hist[c * 256 + v] = unsigned(h[v] + 0.5f);
        unsigned mx = 1;
        for (int v = 1; v < 255; ++v) mx = std::max(mx, hist[c * 256 + v]);
        for (int v = 0; v < 256; ++v) res.hist[size_t(c) * 256 + v] = std::min(1.f, float(hist[c * 256 + v]) / float(mx));
    }
    // histogram image (tests / saveImage): the same three lanes rasterised
    {
        const int LH = 54;
        QImage img(256, LH * 3, QImage::Format_RGB32);
        img.fill(Qt::black);
        for (int c = 0; c < 3; ++c)
            for (int x = 0; x < 256; ++x) {
                const int h = int(res.hist[size_t(c) * 256 + x] * (LH - 2) + 0.5f);
                for (int k = 0; k <= h; ++k) {
                    const int v = k == h ? 255 : 90;
                    img.setPixel(x, c * LH + LH - 1 - k, qRgb(c == 0 ? v : 0, c == 1 ? v : 0, c == 2 ? v : 0));
                }
            }
        res.histogram = img;
    }
    return res;
}

ScopeEngine::ScopeEngine(QObject *parent)
    : QObject(parent), m_shared(std::make_shared<Shared>())
{
    m_clock.start();
    m_timer.setInterval(40);
    m_timer.setTimerType(Qt::CoarseTimer);
    connect(&m_timer, &QTimer::timeout, this, &ScopeEngine::poll);
}

ScopeEngine::~ScopeEngine()
{
    m_timer.stop();
    while (m_busy.load()) QThread::msleep(2);
}

QQuickImageProvider *ScopeEngine::createProvider()
{
    return new ScopeProvider(m_shared);
}

bool ScopeEngine::saveImage(const QString &kind, const QString &path) const
{
    QImage img;
    {
        QMutexLocker l(&m_shared->mutex);
        const auto &r = m_shared->result;
        img = kind == QLatin1String("waveform") ? r.waveform
            : kind == QLatin1String("parade") ? r.parade
            : kind == QLatin1String("vectorscope") ? r.vectorscope : kind == QLatin1String("cie") ? r.cie : r.histogram;
    }
    return !img.isNull() && img.save(path);
}

QVariantMap ScopeEngine::imageStats(const QString &kind) const
{
    QImage img;
    {
        QMutexLocker l(&m_shared->mutex);
        const auto &r = m_shared->result;
        img = kind == QLatin1String("waveform") ? r.waveform
            : kind == QLatin1String("parade") ? r.parade
            : kind == QLatin1String("vectorscope") ? r.vectorscope : kind == QLatin1String("cie") ? r.cie : r.histogram;
    }
    QVariantMap m;
    double lit = 0, sx = 0, sy = 0, sum = 0;
    int peak = 0;
    double dsum = 0;      // summed distance from the D65 point of the CIE image (px)
    for (int y = 0; y < img.height(); ++y) {
        const auto *p = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const int v = qRed(p[x]) + qGreen(p[x]) + qBlue(p[x]);
            if (!v) continue;
            lit += 1; sx += x; sy += y; sum += v;
            dsum += std::hypot(x * 256.0 / img.width() - 88.6, y * 256.0 / img.height() - 161.8);
            peak = std::max(peak, std::max(qRed(p[x]), std::max(qGreen(p[x]), qBlue(p[x]))));
        }
    }
    m[QStringLiteral("lit")] = lit;
    m[QStringLiteral("meanX")] = lit > 0 ? sx / lit / img.width() : 0.0;
    m[QStringLiteral("meanY")] = lit > 0 ? sy / lit / img.height() : 0.0;
    m[QStringLiteral("sum")] = sum;
    m[QStringLiteral("peak")] = peak;
    m[QStringLiteral("d65dist")] = lit > 0 ? dsum / lit : 0.0;   // mean distance of lit pixels from D65 (CIE image)
    m[QStringLiteral("w")] = img.width();
    m[QStringLiteral("h")] = img.height();
    return m;
}

void ScopeEngine::setViewSize(int w, int h)
{
    w = std::clamp(w, 96, 4096);
    h = std::clamp(h, 64, 4096);
    // bucket to 16 px: a drag-resize must not recompute at every pixel
    w = (w + 15) / 16 * 16;
    h = (h + 15) / 16 * 16;
    if (w == m_viewW && h == m_viewH) return;
    m_viewW = w;
    m_viewH = h;
    m_lastPts = -2;                     // the next poll recomputes at the new size
}

QVariantList ScopeEngine::histogramData() const
{
    QMutexLocker l(&m_shared->mutex);
    QVariantList out;
    out.reserve(int(m_shared->result.hist.size()));
    for (float v : m_shared->result.hist) out.append(double(v));
    return out;
}

void ScopeEngine::setActive(bool on)
{
    if (m_active == on) return;
    m_active = on;
    if (on && m_engine) {
        m_lastPts = -2;                 // first poll reads a frame
        m_timer.start();
    } else {
        m_timer.stop();
    }
    emit activeChanged();
}

void ScopeEngine::setEngine(TimelineEngine *e)
{
    if (m_engine == e) return;
    m_engine = e;
    if (m_active && e) { m_lastPts = -2; m_timer.start(); }
    else m_timer.stop();
    emit engineChanged();
}

void ScopeEngine::setBrightness(double b)
{
    b = std::clamp(b, 0.25, 4.0);
    if (qFuzzyCompare(b, m_brightness)) return;
    m_brightness = b;
    m_lastPts = -2;                     // the next poll recomputes the same frame
    emit brightnessChanged();
}

void ScopeEngine::setParadeMode(int m)
{
    m = std::clamp(m, 0, 2);
    if (m == m_pOpt.mode) return;
    m_pOpt.mode = m;
    m_lastPts = -2;
    emit paradeOptionsChanged();
}

void ScopeEngine::setParadeColorize(bool on)
{
    if (on == m_pOpt.colorize) return;
    m_pOpt.colorize = on;
    m_lastPts = -2;
    emit paradeOptionsChanged();
}

void ScopeEngine::setParadeExtents(bool on)
{
    if (on == m_pOpt.extents) return;
    m_pOpt.extents = on;
    m_lastPts = -2;
    emit paradeOptionsChanged();
}

void ScopeEngine::setParadeLevel(double l)
{
    l = std::clamp(l, 0.0, 1.0);
    if (qFuzzyCompare(l + 1.0, m_pOpt.level + 1.0)) return;
    m_pOpt.level = l;
    m_lastPts = -2;
    emit paradeOptionsChanged();
}

void ScopeEngine::setVectorZoom(int z)
{
    z = z == 2 ? 2 : 1;
    if (z == m_vectorZoom) return;
    m_vectorZoom = z;
    m_lastPts = -2;                     // the next poll recomputes the same frame
    emit vectorZoomChanged();
}

void ScopeEngine::touch()
{
    if (!m_active) return;
    m_dirtyMs = m_clock.elapsed();
}

void ScopeEngine::poll()
{
    ++m_polls;
    if (!m_active || !m_engine) return;
    const qint64 pts = m_engine->lastCanvasPtsNs();
    if (pts < 0) return;
    const qint64 now = m_clock.elapsed();
    const bool changed = pts != m_lastPts;
    // a re-render of the same PTS takes a moment to reach the sink
    const bool dirty = m_dirtyMs >= 0 && now - m_dirtyMs >= 120;
    if (!changed && !dirty) return;
    const qint64 gap = m_engine->isPlaying() ? 200 : (dirty && !changed ? 100 : 0);
    if (now - m_lastUpdateMs < gap) return;
    if (m_busy.load()) return;          // drop: the worker is still on the last one

    QImage frame;
    qint64 framePts = pts;
    QElapsedTimer t;
    t.start();
    if (!m_engine->copyLastCanvasFrame(&frame, &framePts, nullptr)) return;
    const double rb = t.nsecsElapsed() / 1e6;
    m_lastPts = framePts;
    m_dirtyMs = -1;
    m_lastUpdateMs = now;
    m_busy = true;
    auto shared = m_shared;
    QPointer<ScopeEngine> self(this);
    const double gain = m_brightness;
    const QSize vsz(m_viewW, m_viewH);
    const int vzoom = m_vectorZoom;
    const ParadeOpts popt = m_pOpt;
    QThreadPool::globalInstance()->start([shared, frame, rb, self, gain, vsz, vzoom, popt]() {
        QElapsedTimer ct;
        ct.start();
        Result r = ScopeEngine::compute(frame, gain, vsz, vzoom, popt);
        const double cms = ct.nsecsElapsed() / 1e6;
        {
            QMutexLocker l(&shared->mutex);
            shared->result = r;
        }
        const int w = frame.width(), pg = r.paradeGap, pn = r.paradePanels, ptw = r.paradeTrace;
        if (self) {
            QMetaObject::invokeMethod(self.data(), [self, rb, cms, w, pg, pn, ptw]() {
                if (!self) return;
                ++self->m_revision;
                ++self->m_updates;
                self->m_srcW = w;
                self->m_gap = pg;
                self->m_panels = pn;
                self->m_traceW = ptw;
                self->m_readbackMs = rb;
                self->m_computeMs = cms;
                self->m_readbackSum += rb;
                self->m_computeSum += cms;
                self->m_busy = false;
                emit self->revisionChanged();
            }, Qt::QueuedConnection);
        }
    });
}
