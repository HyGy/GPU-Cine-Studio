#include "AutoLutMath.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace AutoLutMath {
namespace {

// Pixels as r, g, b floats 0..1.
struct Floats { int w = 0, h = 0; std::vector<float> v; };

Floats floats(const QImage &picture)
{
    const QImage img = picture.convertToFormat(QImage::Format_RGBX8888);
    Floats f{img.width(), img.height(), {}};
    f.v.resize(size_t(f.w) * f.h * 3);
    float *d = f.v.data();
    for (int y = 0; y < f.h; ++y) {
        const uchar *s = img.constScanLine(y);
        for (int x = 0; x < f.w; ++x, s += 4)
            for (int c = 0; c < 3; ++c) *d++ = float(s[c]) / 255.f;
    }
    return f;
}

// How much of each source pixel goes into each target pixel: the mean of the
// covered area when it gets smaller, linear otherwise.
struct Share { int from; std::vector<float> weight; };
std::vector<Share> shares(int from, int to)
{
    std::vector<Share> out(static_cast<size_t>(to));
    const double step = double(from) / to;
    for (int i = 0; i < to; ++i) {
        Share &s = out[size_t(i)];
        if (step > 1) {
            const double a = i * step, b = std::min<double>(a + step, from);
            s.from = int(a);
            for (int k = s.from; k < b - 1e-6; ++k)
                s.weight.push_back(float((std::min(b, k + 1.0) - std::max(a, double(k))) / (b - a)));
        } else {
            const double at = std::clamp((i + 0.5) * step - 0.5, 0.0, from - 1.0);
            s.from = std::min(int(at), std::max(0, from - 2));
            const float u = float(at - s.from);
            s.weight = from > 1 ? std::vector<float>{1 - u, u} : std::vector<float>{1};
        }
    }
    return out;
}

Floats resized(const Floats &f, int w, int h)
{
    if (f.w == w && f.h == h) return f;
    const auto sx = shares(f.w, w), sy = shares(f.h, h);
    Floats mid{w, f.h, std::vector<float>(size_t(w) * f.h * 3)}, out{w, h, std::vector<float>(size_t(w) * h * 3, 0.f)};
    for (int y = 0; y < f.h; ++y)
        for (int x = 0; x < w; ++x) {
            const Share &s = sx[size_t(x)];
            const float *p = &f.v[(size_t(y) * f.w + s.from) * 3];
            float *d = &mid.v[(size_t(y) * w + x) * 3];
            float a[3] = {0, 0, 0};
            for (const float k : s.weight) { for (int c = 0; c < 3; ++c) a[c] += k * p[c]; p += 3; }
            std::copy(a, a + 3, d);
        }
    for (int y = 0; y < h; ++y) {
        const Share &s = sy[size_t(y)];
        float *d = &out.v[size_t(y) * w * 3];
        for (size_t k = 0; k < s.weight.size(); ++k) {
            const float *p = &mid.v[(size_t(s.from) + k) * w * 3];
            for (int i = 0; i < w * 3; ++i) d[i] += s.weight[k] * p[i];
        }
    }
    return out;
}

AiTensor tensor(const QString &name, const QList<qint64> &shape)
{
    qint64 n = 4;
    for (const qint64 d : shape) n *= d;
    return {name, QStringLiteral("f32"), shape, QByteArray(n, '\0')};
}
float *data(AiTensor &t) { return reinterpret_cast<float *>(t.data.data()); }

const AiTensor *find(const QList<AiTensor> &all, const QString &name, const QList<qint64> &shape)
{
    for (const AiTensor &t : all) {
        qint64 n = 4;
        for (const qint64 d : t.shape) n *= d;
        if (t.name == name && t.type == QLatin1String("f32") && t.shape == shape && t.data.size() == n) return &t;
    }
    return nullptr;
}

void lookUp(const Lut3 &l, const float in[3], float out[3])
{
    const int n = l.n;
    int i[3];
    float u[3];
    for (int c = 0; c < 3; ++c) {
        const float p = std::clamp(in[c], 0.f, 1.f) * float(n - 1);
        i[c] = std::min(int(p), n - 2);
        u[c] = p - float(i[c]);
    }
    out[0] = out[1] = out[2] = 0;
    for (int k = 0; k < 8; ++k) {
        const int r = k & 1, g = k >> 1 & 1, b = k >> 2;
        const float w = (r ? u[0] : 1 - u[0]) * (g ? u[1] : 1 - u[1]) * (b ? u[2] : 1 - u[2]);
        const float *v = &l.v[size_t(((i[2] + b) * n + i[1] + g) * n + i[0] + r) * 3];
        for (int c = 0; c < 3; ++c) out[c] += w * v[c];
    }
}

// The 762 numbers AutoLUT gets about the picture's colours.
std::vector<float> statistics(const Floats &f)
{
    const size_t n = f.v.size() / 3;
    const float count = float(std::max<size_t>(n, 1));
    const float *px = f.v.data();
    std::vector<float> luma(n), out;
    out.reserve(762);
    for (size_t i = 0; i < n; ++i) luma[i] = 0.2126f * px[3 * i] + 0.7152f * px[3 * i + 1] + 0.0722f * px[3 * i + 2];
    const auto value = [&](int ch, size_t i) { return ch < 3 ? px[3 * i + size_t(ch)] : luma[i]; };

    std::array<std::array<float, 256>, 4> cdf;
    for (int ch = 0; ch < 4; ++ch) {
        std::array<int, 32> h32{};
        std::array<int, 256> h256{};
        for (size_t i = 0; i < n; ++i) {
            const float v = value(ch, i);
            ++h32[size_t(std::clamp(int(v * 32), 0, 31))];
            ++h256[size_t(std::clamp(int(v * 256), 0, 255))];
        }
        for (const int c : h32) out.push_back(float(c) / count);
        int sum = 0;
        for (size_t i = 0; i < 256; ++i) cdf[size_t(ch)][i] = float(sum += h256[i]) / count;
    }
    static const float quantiles[] = {0.01f, 0.05f, 0.10f, 0.20f, 0.35f, 0.50f, 0.65f, 0.80f, 0.90f, 0.95f, 0.99f};
    for (const auto &c : cdf)
        for (const float q : quantiles) {
            const auto centre = [](qptrdiff i) { return (float(i) + 0.5f) / 256.f; };
            const qptrdiff j = std::upper_bound(c.begin(), c.end(), q) - c.begin() - 1;
            if (j < 0) out.push_back(centre(0));
            else if (j >= 255) out.push_back(centre(255));
            else out.push_back(centre(j) + (q - c[size_t(j)]) / (c[size_t(j) + 1] - c[size_t(j)]) / 256.f);
        }

    // 12 hues: how much, how colourful (mean, 90th percentile), how bright
    const double w[3] = {0.2126, 0.7152, 0.0722}, wl = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    double z[3], a[3] = {1, -0.5, -0.5};
    for (int c = 0; c < 3; ++c) z[c] = w[c] / wl;
    const double dot = a[0] * z[0] + a[1] * z[1] + a[2] * z[2];
    for (int c = 0; c < 3; ++c) a[c] -= dot * z[c];
    const double al = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    for (double &c : a) c /= al;
    const double b[3] = {z[1] * a[2] - z[2] * a[1], z[2] * a[0] - z[0] * a[2], z[0] * a[1] - z[1] * a[0]};
    std::array<std::vector<float>, 12> chroma;
    std::array<double, 12> light{};
    for (size_t i = 0; i < n; ++i) {
        double u1 = 0, u2 = 0;
        for (size_t c = 0; c < 3; ++c) { const double d = px[3 * i + c] - luma[i]; u1 += d * a[c]; u2 += d * b[c]; }
        const double r = std::sqrt(u1 * u1 + u2 * u2);
        if (r <= 0.02) continue;
        const size_t s = size_t(std::clamp(int((std::atan2(u2, u1) + M_PI) / (2 * M_PI) * 12), 0, 11));
        chroma[s].push_back(float(r));
        light[s] += luma[i];
    }
    for (size_t s = 0; s < 12; ++s) {
        std::vector<float> &c = chroma[s];
        if (c.empty()) { out.insert(out.end(), 4, 0.f); continue; }
        double sum = 0;
        for (const float v : c) sum += v;
        std::sort(c.begin(), c.end());
        const double at = 0.9 * double(c.size() - 1);
        const size_t k = size_t(at), k1 = std::min(k + 1, c.size() - 1);
        out.push_back(float(c.size()) / count);
        out.push_back(float(sum / double(c.size())));
        out.push_back(float(light[s] / double(c.size())));
        out.push_back(c.size() >= 8 ? float(c[k] + (at - double(k)) * (c[k1] - c[k])) : c.back());
    }

    // dark, middle, bright: mean and spread of r, g, b, red-green, blue-yellow
    double m[3][5] = {}, q[3][5] = {}, zn[3] = {};
    std::array<float, 512> cells{};
    for (size_t i = 0; i < n; ++i) {
        const float *p = px + 3 * i;
        const int zone = luma[i] < 0.33f ? 0 : luma[i] <= 0.67f ? 1 : 2;
        const double five[5] = {p[0], p[1], p[2], double(p[0]) - p[1], p[2] - 0.5 * (double(p[0]) + p[1])};
        zn[zone] += 1;
        for (int k = 0; k < 5; ++k) { m[zone][k] += five[k]; q[zone][k] += five[k] * five[k]; }
        const auto cell = [&](int c) { return size_t(std::clamp(int(p[c] * 8), 0, 7)); };
        ++cells[cell(2) * 64 + cell(1) * 8 + cell(0)];
    }
    for (int zone = 0; zone < 3; ++zone) {
        const double k = zn[zone] > 0 ? 1 / zn[zone] : 0;
        for (const double v : m[zone]) out.push_back(float(v * k));
        for (int i = 0; i < 5; ++i) out.push_back(float(std::sqrt(std::max(0.0, q[zone][i] * k - m[zone][i] * k * m[zone][i] * k))));
    }
    for (const float c : cells) out.push_back(std::sqrt(c / count));
    return out;
}

} // namespace

Lut3 Lut3::identity(int n)
{
    Lut3 l{n, {}};
    l.v.reserve(size_t(n) * n * n * 3);
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r)
                for (const int c : {r, g, b}) l.v.push_back(float(c) / float(n - 1));
    return l;
}

QImage apply(const Lut3 &lut, const QImage &picture)
{
    if (lut.isNull()) return picture;
    QImage img = picture.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < img.height(); ++y) {
        uchar *s = img.scanLine(y);
        for (int x = 0; x < img.width(); ++x, s += 4) {
            const float in[3] = {s[0] / 255.f, s[1] / 255.f, s[2] / 255.f};
            float out[3];
            lookUp(lut, in, out);
            for (int c = 0; c < 3; ++c) s[c] = uchar(std::clamp(out[c], 0.f, 1.f) * 255.f + 0.5f);
        }
    }
    return img;
}

QByteArray toCube(const Lut3 &lut, const QString &title)
{
    QString name = title;
    name.remove(QLatin1Char('"')).remove(QLatin1Char('\n')).remove(QLatin1Char('\r'));
    QByteArray t = "TITLE \"" + name.toUtf8() + "\"\nLUT_3D_SIZE " + QByteArray::number(lut.n)
                 + "\nDOMAIN_MIN 0.0 0.0 0.0\nDOMAIN_MAX 1.0 1.0 1.0\n";
    t.reserve(t.size() + qsizetype(lut.v.size()) * 9);
    for (size_t i = 0; i < lut.v.size(); ++i) {
        t += QByteArray::number(double(lut.v[i]), 'f', 6);      // always with a point, whatever the language
        t += i % 3 == 2 ? '\n' : ' ';
    }
    return t;
}

Lut3 fromCube(const QByteArray &text, QString *error)
{
    const auto fail = [&](const QString &why) { if (error) *error = why; return Lut3(); };
    Lut3 l;
    double lo[3] = {0, 0, 0}, hi[3] = {1, 1, 1};
    for (const QByteArray &raw : text.split('\n')) {
        const QByteArray line = raw.simplified();
        if (line.isEmpty() || line.startsWith('#')) continue;
        const QList<QByteArray> w = line.split(' ');
        bool ok = false;
        const double first = w[0].toDouble(&ok);
        if (!ok) {
            const QByteArray key = w[0].toUpper();
            if (key == "LUT_1D_SIZE") return fail(QStringLiteral("This is a 1D LUT. Only 3D LUTs can be used."));
            if (key == "LUT_3D_SIZE") {
                l.n = w.size() > 1 ? w[1].toInt() : 0;
                if (l.n < 2 || l.n > 256) return fail(QStringLiteral("The size of the LUT is not usable."));
                l.v.reserve(size_t(l.n) * l.n * l.n * 3);
            }
            if ((key == "DOMAIN_MIN" || key == "DOMAIN_MAX") && w.size() == 4)
                for (int c = 0; c < 3; ++c) (key == "DOMAIN_MIN" ? lo : hi)[c] = w[c + 1].toDouble();
            continue;
        }
        if (l.n == 0) return fail(QStringLiteral("This is not a 3D LUT (.cube) file."));
        double v[3] = {first, 0, 0};
        if (w.size() < 3) return fail(QStringLiteral("The file is damaged."));
        for (int c = 1; c < 3; ++c) { v[c] = w[c].toDouble(&ok); if (!ok) return fail(QStringLiteral("The file is damaged.")); }
        for (const double c : v) { if (!std::isfinite(c)) return fail(QStringLiteral("The file is damaged.")); l.v.push_back(float(c)); }
        if (l.v.size() > size_t(l.n) * l.n * l.n * 3) return fail(QStringLiteral("The file is damaged: it has too many lines."));
    }
    if (l.n == 0) return fail(QStringLiteral("This is not a 3D LUT (.cube) file."));
    if (l.isNull()) return fail(QStringLiteral("The file is damaged: lines are missing."));
    if (lo[0] != 0 || lo[1] != 0 || lo[2] != 0 || hi[0] != 1 || hi[1] != 1 || hi[2] != 1)
        return fail(QStringLiteral("Only LUTs for values from 0 to 1 can be used (DOMAIN_MIN / DOMAIN_MAX)."));
    return l;
}

QList<AiTensor> autoLutInputs(const QImage &picture)
{
    if (picture.isNull()) return {};
    Floats f = floats(picture);
    if (std::max(f.w, f.h) > 1000) {
        const double s = 1000.0 / std::max(f.w, f.h);
        f = resized(f, std::max(1, int(std::lround(f.w * s))), std::max(1, int(std::lround(f.h * s))));
    }
    AiTensor stats = tensor(QStringLiteral("stats_762"), {1, 762});
    const std::vector<float> st = statistics(f);
    std::memcpy(stats.data.data(), st.data(), size_t(stats.data.size()));
    AiTensor rgba = tensor(QStringLiteral("rgba_224"), {1, 4, 224, 224});
    const Floats small = resized(f, 224, 224);
    float *d = data(rgba);
    constexpr size_t plane = 224 * 224;
    for (size_t i = 0; i < plane; ++i)
        for (size_t c = 0; c < 4; ++c) d[c * plane + i] = c < 3 ? std::clamp(small.v[3 * i + c], 0.f, 1.f) : 1.f;
    return {rgba, stats};
}

Lut3 autoLutResult(const QList<AiTensor> &outputs)
{
    const AiTensor *one = find(outputs, QStringLiteral("lut_1d"), {1, 3, 256});
    const AiTensor *three = find(outputs, QStringLiteral("lut_3d"), {1, 3, kSize, kSize, kSize});
    if (!one || !three) return {};
    const auto *curve = reinterpret_cast<const float *>(one->data.constData());
    const auto *cube = reinterpret_cast<const float *>(three->data.constData());
    constexpr size_t plane = size_t(kSize) * kSize * kSize;
    Lut3 second{kSize, std::vector<float>(plane * 3)};
    for (size_t i = 0; i < plane; ++i) for (size_t c = 0; c < 3; ++c) second.v[3 * i + c] = cube[c * plane + i];
    Lut3 out = Lut3::identity(kSize);
    for (size_t i = 0; i < plane; ++i) {
        float mid[3];
        for (size_t c = 0; c < 3; ++c) {
            const float p = out.v[3 * i + c] * 255;
            const int k = std::min(int(p), 254);
            const float *v = curve + c * 256 + k;
            mid[c] = v[0] + (p - float(k)) * (v[1] - v[0]);
        }
        lookUp(second, mid, &out.v[3 * i]);
        for (size_t c = 0; c < 3; ++c) {
            float &v = out.v[3 * i + c];
            if (!std::isfinite(v)) return {};
            v = std::clamp(v, 0.f, 1.f);
        }
    }
    return out;
}

Lut3 mean(const Lut3 &a, const Lut3 &b)
{
    if (a.isNull() || a.n != b.n) return b;
    if (b.isNull()) return a;
    Lut3 out = a;
    for (size_t i = 0; i < out.v.size(); ++i) out.v[i] = (out.v[i] + b.v[i]) / 2;
    return out;
}

QList<AiTensor> deepLpfInputs(const QImage &picture)
{
    if (picture.isNull()) return {};
    constexpr int W = 960, H = 512;
    const bool upright = picture.height() > picture.width();
    const Floats f = resized(floats(upright ? picture.transformed(QTransform().rotate(90)) : picture), W, H);
    AiTensor t = tensor(QStringLiteral("image"), {1, 3, H, W});
    float *d = data(t);
    constexpr size_t plane = size_t(W) * H;
    for (size_t i = 0; i < plane; ++i) for (size_t c = 0; c < 3; ++c) d[c * plane + i] = std::clamp(f.v[3 * i + c], 0.f, 1.f);
    return {t};
}

Lut3 fit(const AiTensor &in, const AiTensor &out)
{
    if (in.shape != out.shape || in.shape.size() != 4 || in.shape[1] != 3 || in.data.size() != out.data.size()) return {};
    const auto *a = reinterpret_cast<const float *>(in.data.constData());
    const auto *b = reinterpret_cast<const float *>(out.data.constData());
    const size_t pixels = size_t(in.data.size()) / 12;
    constexpr int N = kSize;
    constexpr size_t cells = size_t(N) * N * N;
    using Grid = std::vector<std::array<double, 4>>;     // the change of r, g, b, and how many pixels say so
    Grid sum(cells, {0, 0, 0, 0});
    for (size_t p = 0; p < pixels; ++p) {
        int i[3];
        double u[3], change[3];
        for (size_t c = 0; c < 3; ++c) {
            const double x = std::clamp(a[c * pixels + p], 0.f, 1.f), at = x * (N - 1), y = b[c * pixels + p];
            if (!std::isfinite(y)) return {};
            i[c] = std::min(int(at), N - 2);
            u[c] = at - i[c];
            change[c] = std::clamp(y, 0.0, 1.0) - x;
        }
        for (int k = 0; k < 8; ++k) {
            const int r = k & 1, g = k >> 1 & 1, bl = k >> 2;
            const double w = (r ? u[0] : 1 - u[0]) * (g ? u[1] : 1 - u[1]) * (bl ? u[2] : 1 - u[2]);
            auto &cell = sum[size_t(((i[2] + bl) * N + i[1] + g) * N + i[0] + r)];
            for (size_t c = 0; c < 3; ++c) cell[c] += w * change[c];
            cell[3] += w;
        }
    }
    // Holes are filled by ever wider neighbourhoods that count ever less.
    Grid all = sum;
    static const double steps[][2] = {{1, .1}, {2.5, 1e-2}, {6, 1e-4}, {14, 1e-6}};
    for (const auto &[sigma, share] : steps) {
        double weight[N][N] = {};
        const int reach = int(4 * sigma + 0.5);
        double total = 0;
        for (int d = -reach; d <= reach; ++d) total += std::exp(-0.5 * d * d / (sigma * sigma));
        for (int i = 0; i < N; ++i)
            for (int d = -reach; d <= reach; ++d) {
                int j = ((i + d) % (2 * N) + 2 * N) % (2 * N);      // mirrored at the ends
                if (j >= N) j = 2 * N - 1 - j;
                weight[i][j] += std::exp(-0.5 * d * d / (sigma * sigma)) / total;
            }
        Grid g = sum, next(cells);
        for (const size_t stride : {size_t(1), size_t(N), size_t(N) * N}) {
            for (size_t c = 0; c < cells; ++c) {
                const size_t i = c / stride % N, start = c - i * stride;
                std::array<double, 4> v{0, 0, 0, 0};
                for (size_t j = 0; j < size_t(N); ++j)
                    for (size_t k = 0; k < 4; ++k) v[k] += weight[i][j] * g[start + j * stride][k];
                next[c] = v;
            }
            std::swap(g, next);
        }
        for (size_t c = 0; c < cells; ++c) for (size_t k = 0; k < 4; ++k) all[c][k] += share * g[c][k];
    }
    Lut3 lut = Lut3::identity(N);
    for (size_t c = 0; c < cells; ++c)
        for (size_t k = 0; k < 3; ++k)
            lut.v[3 * c + k] = float(std::clamp(double(lut.v[3 * c + k]) + all[c][k] / std::max(all[c][3], 1e-30), 0.0, 1.0));
    return lut;
}

} // namespace AutoLutMath
