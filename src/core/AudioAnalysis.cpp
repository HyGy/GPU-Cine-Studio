#include "AudioAnalysis.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kPi = 3.14159265358979323846;
constexpr int kTaps = 12;                    // per phase of the interpolation filter
constexpr float kFullScale = 32766.5f / 32768.0f;   // 16 bit reaches 32767/32768
constexpr double kMergeS = 0.1;              // clipped places closer than this are one

double lufs(double meanSquare)
{
    return meanSquare > 0 ? -0.691 + 10.0 * std::log10(meanSquare) : -kInf;
}

double percentile(const std::vector<double> &sorted, double p)
{
    return sorted[size_t(std::lround(p * double(sorted.size() - 1)))];
}

// Mean of the values above `gate` (in the energy domain), 0 = none.
double gatedMean(const std::vector<double> &v, double gate)
{
    double sum = 0;
    size_t n = 0;
    for (double e : v)
        if (e > gate) { sum += e; ++n; }
    return n ? sum / double(n) : 0;
}

// Means of `len` neighbouring blocks, one per block step.
std::vector<double> sliding(const std::vector<double> &blocks, size_t len)
{
    std::vector<double> out;
    if (blocks.size() < len) return out;
    out.reserve(blocks.size() - len + 1);
    for (size_t i = 0; i + len <= blocks.size(); ++i)
        out.push_back(std::accumulate(blocks.begin() + qint64(i), blocks.begin() + qint64(i + len), 0.0) / double(len));
    return out;
}

using Cplx = std::complex<float>;

// In place, a power of two long; tw: the first half circle.
void fft(Cplx *a, size_t n, const Cplx *tw)
{
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const size_t half = len / 2, step = n / len;
        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < half; ++k) {
                const Cplx w = tw[k * step], b = a[i + k + half];
                const Cplx t(b.real() * w.real() - b.imag() * w.imag(), b.real() * w.imag() + b.imag() * w.real());
                a[i + k + half] = a[i + k] - t;
                a[i + k] += t;
            }
    }
}

} // namespace

AudioAnalysis::AudioAnalysis(int rate, int channels, const QVector<double> &weights, const Options &opt)
    : m_rate(rate), m_ch(channels), m_weights(weights), m_opt(opt)
{
    m_weights.resize(channels);
    for (int i = int(weights.size()); i < channels; ++i) m_weights[i] = 1.0;

    // K weighting for any sample rate: the analogue prototypes behind the
    // 48 kHz coefficients of BS.1770.
    {
        double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        double K = std::tan(kPi * f0 / rate), Vh = std::pow(10.0, G / 20.0), Vb = std::pow(Vh, 0.4996667741545416);
        double a0 = 1.0 + K / Q + K * K;
        m_shelf = {(Vh + Vb * K / Q + K * K) / a0, 2.0 * (K * K - Vh) / a0, (Vh - Vb * K / Q + K * K) / a0,
                   2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0};
        f0 = 38.13547087602444;
        Q = 0.5003270373238773;
        K = std::tan(kPi * f0 / rate);
        a0 = 1.0 + K / Q + K * K;
        m_high = {1.0, -2.0, 1.0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0};
    }
    m_z.assign(size_t(channels) * 4, 0.0);
    m_blockLen = std::max(1, int(std::lround(rate * 0.1)));

    // Windowed sinc, `m_over` phases of kTaps taps.
    m_over = rate >= 192000 ? 1 : rate >= 96000 ? 2 : 4;
    const int len = m_over * kTaps + 1;
    m_phases.assign(size_t(m_over), std::vector<float>(kTaps, 0.0f));
    for (int i = 0; i < len - 1; ++i) {
        const double m = i - (len - 1) / 2.0;
        const double s = std::fabs(m) < 1e-9 ? 1.0 : std::sin(m * kPi / m_over) / (m * kPi / m_over);
        const double w = 0.5 * (1.0 - std::cos(2.0 * kPi * i / (len - 1)));
        m_phases[size_t(i % m_over)][size_t(i / m_over)] = float(s * w);
    }
    for (const auto &p : m_phases) {
        float sum = 0;
        for (float c : p) sum += std::fabs(c);
        m_bound = std::max(m_bound, sum);
    }
    m_hist.assign(size_t(channels) * (kTaps - 1), 0.0f);

    m_runs.resize(size_t(channels));
    m_overRuns.resize(size_t(channels));
    m_silent = float(std::pow(10.0, opt.silenceDb / 20.0));

    // About 23 ms windows, a quarter of it per step.
    m_fft = 256;
    while (m_fft * 1.5 < rate * 0.023) m_fft *= 2;
    m_hop = m_fft / 4;
    m_window.resize(size_t(m_fft));
    for (int i = 0; i < m_fft; ++i) m_window[size_t(i)] = float(0.5 - 0.5 * std::cos(2.0 * kPi * i / m_fft));
    m_fftBuf.resize(size_t(m_fft));
    m_twiddle.resize(size_t(m_fft / 2));
    for (int i = 0; i < m_fft / 2; ++i) m_twiddle[size_t(i)] = std::polar(1.0f, float(-2.0 * kPi * i / m_fft));
    const auto mel = [](double f) { return 1127.0 * std::log(1.0 + f / 700.0); };
    const double lo = mel(30), hi = mel(std::min(8000.0, rate * 0.45));
    m_bands = 40;
    m_bandOf.assign(size_t(m_fft / 2), -1);
    m_bandSize.assign(size_t(m_bands), 0);
    for (int i = 1; i < m_fft / 2; ++i) {
        const double p = (mel(double(i) * rate / m_fft) - lo) / (hi - lo);
        if (p < 0 || p >= 1) continue;
        m_bandOf[size_t(i)] = int(p * m_bands);
        ++m_bandSize[size_t(int(p * m_bands))];
    }
}

void AudioAnalysis::feedSilence(qint64 frames)
{
    const std::vector<float> zero(size_t(4096 * m_ch), 0.0f);
    for (; frames > 0; frames -= 4096) feed(zero.data(), std::min<qint64>(frames, 4096));
}

void AudioAnalysis::feed(const float *x, qint64 frames)
{
    // In small pieces: the data stays in the cache for all the measurements.
    while (frames > 0) {
        const qint64 n = std::min<qint64>(frames, 1024);
        if (m_opt.loudness) {
            kWeight(x, n);
            truePeak(x, n);
        }
        if (m_opt.clipping) clips(x, n);
        if (m_opt.silences || m_opt.beats) silence(x, n);
        if (m_opt.beats) onsets(x, n);
        m_frames += n;
        x += n * m_ch;
        frames -= n;
    }
}

void AudioAnalysis::kWeight(const float *x, qint64 n)
{
    const Biquad s = m_shelf, h = m_high;
    for (qint64 done = 0; done < n;) {
        const qint64 part = std::min<qint64>(n - done, m_blockLen - m_blockPos);
        for (int c = 0; c < m_ch; ++c) {
            if (m_weights[c] == 0.0) continue;
            double *z = &m_z[size_t(c) * 4];
            double z0 = z[0], z1 = z[1], z2 = z[2], z3 = z[3], sum = 0;
            const float *p = x + done * m_ch + c;
            for (qint64 i = 0; i < part; ++i, p += m_ch) {
                const double in = double(*p);
                const double y = s.b0 * in + z0;
                z0 = s.b1 * in - s.a1 * y + z1;
                z1 = s.b2 * in - s.a2 * y;
                const double k = h.b0 * y + z2;
                z2 = h.b1 * y - h.a1 * k + z3;
                z3 = h.b2 * y - h.a2 * k;
                sum += k * k;
            }
            // no denormals in long silences
            for (double *v : {&z0, &z1, &z2, &z3})
                if (std::fabs(*v) < 1e-30) *v = 0;
            z[0] = z0; z[1] = z1; z[2] = z2; z[3] = z3;
            m_blockSum += m_weights[c] * sum;
        }
        done += part;
        m_blockPos += int(part);
        if (m_blockPos == m_blockLen) {
            m_blocks.push_back(m_blockSum / m_blockLen);
            m_blockSum = 0;
            m_blockPos = 0;
        }
    }
}

void AudioAnalysis::truePeak(const float *x, qint64 n)
{
    float peak = 0;
    for (qint64 i = 0; i < n * m_ch; ++i) peak = std::max(peak, std::fabs(x[i]));
    m_peak = std::max(m_peak, peak);
    float histPeak = 0;
    for (float v : m_hist) histPeak = std::max(histPeak, std::fabs(v));
    const qint64 keep = kTaps - 1;
    // Quiet pieces cannot hold the peak: no need to interpolate them.
    if (m_over > 1 && std::max(peak, histPeak) * m_bound > m_true) {
        std::vector<float> line(size_t(keep + n));
        for (int c = 0; c < m_ch; ++c) {
            for (qint64 i = 0; i < keep; ++i) line[size_t(i)] = m_hist[size_t(i * m_ch + c)];
            for (qint64 i = 0; i < n; ++i) line[size_t(keep + i)] = x[i * m_ch + c];
            for (const auto &phase : m_phases) {
                const float *h = phase.data();
                for (qint64 i = 0; i < n; ++i) {
                    const float *p = line.data() + i + keep;
                    float y = 0;
                    for (int t = 0; t < kTaps; ++t) y += h[t] * p[-t];
                    m_true = std::max(m_true, std::fabs(y));
                }
            }
        }
    }
    m_true = std::max(m_true, peak);
    std::vector<float> all(m_hist);
    all.insert(all.end(), x + std::max<qint64>(0, n - keep) * m_ch, x + n * m_ch);
    std::copy(all.end() - keep * m_ch, all.end(), m_hist.begin());
}

void AudioAnalysis::addSpan(QVector<Span> &list, qint64 start, qint64 end, float peak, int ch, qint64 samples)
{
    const double s = double(start) / m_rate, e = double(end) / m_rate;
    if (!list.isEmpty() && s - list.last().end < kMergeS) {
        Span &l = list.last();
        l.start = std::min(l.start, s);
        l.end = std::max(l.end, e);
        l.peak = std::max(l.peak, double(peak));
        l.channels |= 1u << (ch & 31);
        l.samples += samples;
        return;
    }
    if (list.size() >= kMaxSpans) {
        m_cut = true;
        return;
    }
    list.append({s, e, double(peak), 1u << (ch & 31), samples});
}

void AudioAnalysis::endRun(int ch, qint64 end)
{
    Run &r = m_runs[size_t(ch)];
    if (r.count >= 3) addSpan(m_clipSpans, r.start, end, r.peak, ch, r.count);
    r = Run();
}

void AudioAnalysis::clips(const float *x, qint64 n)
{
    for (int c = 0; c < m_ch; ++c) {
        const float *p = x + c;
        for (qint64 i = 0; i < n; ++i, p += m_ch) {
            const float a = std::fabs(*p);
            Run &r = m_runs[size_t(c)];
            if (a < kFullScale) {
                if (r.count) endRun(c, m_frames + i);
            } else {
                const int sign = *p > 0 ? 1 : -1;
                if (r.count && r.sign != sign) endRun(c, m_frames + i);
                if (!r.count) { r.start = m_frames + i; r.sign = sign; }
                ++r.count;
                r.peak = std::max(r.peak, a);
            }
            if (a > 1.00001f) {
                ++m_overSamples;
                addSpan(m_overSpans, m_frames + i, m_frames + i + 1, a, c, 1);
            }
        }
    }
}

void AudioAnalysis::silence(const float *x, qint64 n)
{
    for (qint64 i = 0; i < n; ++i) {
        bool quiet = true;
        for (int c = 0; c < m_ch; ++c) quiet = quiet && std::fabs(x[i * m_ch + c]) < m_silent;
        if (quiet == m_isSilent) continue;
        const qint64 at = m_frames + i;
        if (quiet) m_silentFrom = at;
        else if (at - m_silentFrom >= qint64(m_opt.silenceMinS * m_rate)) {
            if (m_silences.size() < kMaxSpans) m_silences.append({double(m_silentFrom) / m_rate, double(at) / m_rate, 0, 0, 0});
            else m_cut = true;
        }
        m_isSilent = quiet;
    }
}

void AudioAnalysis::onsets(const float *x, qint64 n)
{
    for (qint64 i = 0; i < n; ++i) {
        float s = 0;
        for (int c = 0; c < m_ch; ++c) s += x[i * m_ch + c];
        m_mono.push_back(s / float(m_ch));
        if (int(m_mono.size()) == m_fft) {
            onsetFrame();
            m_mono.erase(m_mono.begin(), m_mono.begin() + m_hop);
        }
    }
}

// Mean rise of the log energy over the bands since the last frame.
void AudioAnalysis::onsetFrame()
{
    Cplx *buf = m_fftBuf.data();
    for (int i = 0; i < m_fft; ++i) buf[i] = m_mono[size_t(i)] * m_window[size_t(i)];
    fft(buf, size_t(m_fft), m_twiddle.data());
    std::vector<float> e(size_t(m_bands), 0.0f);
    for (int i = 1; i < m_fft / 2; ++i)
        if (m_bandOf[size_t(i)] >= 0) e[size_t(m_bandOf[size_t(i)])] += buf[i].real() * buf[i].real() + buf[i].imag() * buf[i].imag();
    const float scale = 4.0f / float(m_fft) / float(m_fft);
    float rise = 0;
    int used = 0;
    for (int b = 0; b < m_bands; ++b) {
        if (!m_bandSize[size_t(b)]) { e[size_t(b)] = 0; continue; }
        e[size_t(b)] = 10.0f * std::log10(e[size_t(b)] * scale + 1e-8f);    // floor -80 dBFS
        if (!m_last.empty()) rise += std::max(0.0f, e[size_t(b)] - m_last[size_t(b)]);
        ++used;
    }
    m_onset.push_back(used && !m_last.empty() ? rise / float(used) : 0.0f);
    m_last = std::move(e);
}

AudioAnalysis::Result AudioAnalysis::finish()
{
    Result r;
    r.duration = double(m_frames) / m_rate;
    if (m_opt.clipping) {
        for (int c = 0; c < m_ch; ++c) endRun(c, m_frames);
        const auto byStart = [](const Span &a, const Span &b) { return a.start < b.start; };
        std::sort(m_clipSpans.begin(), m_clipSpans.end(), byStart);
        std::sort(m_overSpans.begin(), m_overSpans.end(), byStart);
        r.clipping = m_clipSpans;
        r.over = m_overSpans;
        r.overSamples = m_overSamples;
    }
    if (m_isSilent && m_frames - m_silentFrom >= qint64(m_opt.silenceMinS * m_rate)) {
        m_silences.append({double(m_silentFrom) / m_rate, r.duration, 0, 0, 0});
        m_isSilent = false;
    }
    r.silences = m_silences;
    if (m_opt.loudness) finishLoudness(r);
    if (m_opt.beats) finishBeats(r);
    if (!m_opt.silences) r.silences.clear();
    r.listsCut = m_cut;
    return r;
}

void AudioAnalysis::finishLoudness(Result &r) const
{
    r.truePeak = m_true;
    r.samplePeak = m_peak;
    const std::vector<double> momentary = sliding(m_blocks, 4), shortTerm = sliding(m_blocks, 30);
    const double absolute = std::pow(10.0, (-70.0 + 0.691) / 10.0);
    const double rel = gatedMean(momentary, absolute) * 0.1;              // -10 LU
    r.integrated = lufs(gatedMean(momentary, std::max(absolute, rel)));
    r.maxMomentary = momentary.empty() ? -kInf : lufs(*std::max_element(momentary.begin(), momentary.end()));
    r.maxShortTerm = shortTerm.empty() ? -kInf : lufs(*std::max_element(shortTerm.begin(), shortTerm.end()));
    const double gate = std::max(absolute, gatedMean(shortTerm, absolute) * 0.01);   // -20 LU
    std::vector<double> kept;
    for (double e : shortTerm)
        if (e > gate) kept.push_back(e);
    std::sort(kept.begin(), kept.end());
    if (!kept.empty()) r.range = lufs(percentile(kept, 0.95)) - lufs(percentile(kept, 0.10));

    std::vector<double> blocks = m_blocks;
    if (m_blockPos > 0 && (blocks.empty() || m_blockPos > m_blockLen / 2)) blocks.push_back(m_blockSum / m_blockPos);
    if (m_opt.curvePoints > 0 && !blocks.empty()) {
        // whole tenths of a second per point
        const size_t per = (blocks.size() + size_t(m_opt.curvePoints) - 1) / size_t(m_opt.curvePoints);
        r.curveStep = double(per) * m_blockLen / m_rate;
        for (size_t i = 0; i < blocks.size(); i += per) {
            const size_t end = std::min(blocks.size(), i + per);
            r.curve.append(lufs(std::accumulate(blocks.begin() + qint64(i), blocks.begin() + qint64(end), 0.0) / double(end - i)));
        }
    }
}

void AudioAnalysis::finishBeats(Result &r) const
{
    const double hop = double(m_hop) / m_rate;
    const int n = int(m_onset.size());
    if (n * hop < 4.0) return;             // too short to hear a pulse in it

    // Smoothed (a beat may fall between two steps) and without the slow part.
    std::vector<float> o(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const auto at = [&](int k) { return m_onset[size_t(std::clamp(k, 0, n - 1))]; };
        o[size_t(i)] = 0.4f * at(i) + 0.24f * (at(i - 1) + at(i + 1)) + 0.06f * (at(i - 2) + at(i + 2));
    }
    const int half = std::max(1, int(0.5 / hop));
    std::vector<double> sum(size_t(n) + 1, 0.0);
    for (int i = 0; i < n; ++i) sum[size_t(i) + 1] = sum[size_t(i)] + double(o[size_t(i)]);
    std::vector<float> x(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const int a = std::max(0, i - half), b = std::min(n, i + half + 1);
        x[size_t(i)] = o[size_t(i)] - float((sum[size_t(b)] - sum[size_t(a)]) / (b - a));
    }

    // How well every window repeats itself after a lag, per window of 12 s.
    const int minLag = std::max(2, int(60.0 / 220.0 / hop)), maxLag = int(60.0 / 40.0 / hop) + 1;
    const int win = std::min(n, int(12.0 / hop)), step = std::max(1, win / 2);
    const auto prior = [&](double lag) {             // around 120 BPM
        const double d = std::log2(60.0 / (lag * hop) / 120.0) / 1.0;
        return std::exp(-0.5 * d * d);
    };
    struct Win { int start; double energy; double lag; double r; std::vector<float> ac; };
    std::vector<Win> wins;
    std::vector<double> total(size_t(maxLag) + 2, 0.0);
    for (int s = 0; s == 0 || s + win <= n; s += step) {
        Win w{s, 0, 0, 0, std::vector<float>(size_t(maxLag) + 2, 0.0f)};
        for (int i = s; i < s + win; ++i) w.energy += double(x[size_t(i)]) * x[size_t(i)];
        // onsets of less than 0.1 dB on average: a steady tone or silence
        if (w.energy / win > 0.01) {
            for (int lag = minLag - 1; lag <= maxLag + 1; ++lag) {
                float acc = 0;
                const float *p = x.data() + s, *q = p + lag;
                for (int i = 0; i < win - lag; ++i) acc += p[i] * q[i];
                w.ac[size_t(lag)] = float(double(acc) / w.energy * win / (win - lag));
                total[size_t(lag)] += double(w.ac[size_t(lag)]);
            }
        } else {
            w.energy = 0;
        }
        wins.push_back(std::move(w));
    }
    const auto best = [&](const auto &ac) {
        double top = 0;
        int at = 0;
        for (int lag = minLag; lag <= maxLag; ++lag) {
            const double v = double(ac[size_t(lag)]);
            if (v < double(ac[size_t(lag) - 1]) || v < double(ac[size_t(lag) + 1])) continue;
            if (v * prior(lag) > top) { top = v * prior(lag); at = lag; }
        }
        return at;
    };
    int lag0 = best(total);
    if (!lag0) return;
    // As strong at half the lag: every pulse is the same, so that is the beat.
    for (int k = std::max(minLag, lag0 / 2 - 1); k <= std::min(maxLag, lag0 / 2 + 1); ++k)
        if (total[size_t(k)] > 0.85 * total[size_t(lag0)] && total[size_t(k)] >= total[size_t(k) - 1]
            && total[size_t(k)] >= total[size_t(k) + 1]) { lag0 = k; break; }
    double lag = lag0;
    {
        const double a = total[size_t(lag0) - 1], b = total[size_t(lag0)], c = total[size_t(lag0) + 1];
        if (a - 2 * b + c < -1e-12) lag += 0.5 * (a - c) / (a - 2 * b + c);
    }

    // Confidence: how strongly the windows repeat at this very tempo, and how
    // many of them have it as their own best one (half and double count too).
    // Noise and speech repeat weakly and in every window at another lag.
    double strength = 0, agree = 0;
    int heard = 0;
    for (Win &w : wins) {
        if (w.energy <= 0) continue;
        ++heard;
        const int own = best(w.ac);
        for (int k = int(lag) - 1; k <= int(lag) + 2; ++k)
            if (k >= minLag && k <= maxLag) w.r = std::max(w.r, double(w.ac[size_t(k)]));
        strength += w.r;
        if (own) {
            const double q = std::log2(double(own) / lag);
            if (std::fabs(q - std::round(q)) < 0.06 && std::fabs(q) < 1.5) agree += 1;
        }
    }
    if (!heard) return;
    strength /= heard;
    agree /= heard;
    r.confidence = std::clamp((strength - 0.1) / 0.3, 0.0, 1.0) * agree;
    if (heard == 1) r.confidence *= std::min(1.0, win * hop / 12.0);    // one short window proves little
    r.tempo = 60.0 / (lag * hop);
    if (r.confidence < kReliable) return;

    // Beat times: the path with the strongest onsets whose steps stay close to
    // the period.
    double var = 0;
    for (float v : x) var += double(v) * v;
    const float norm = float(1.0 / std::sqrt(std::max(1e-12, var / n)));
    const int lo = std::max(1, int(lag * 0.5)), hi = int(lag * 2.0);
    std::vector<float> penalty(size_t(hi) + 1, 0.0f);
    for (int d = lo; d <= hi; ++d) penalty[size_t(d)] = float(-100.0 * std::pow(std::log(d / lag), 2));
    std::vector<float> score(static_cast<size_t>(n));
    std::vector<int> from(size_t(n), -1);
    for (int i = 0; i < n; ++i) {
        float top = 0;
        for (int d = lo; d <= hi && d <= i; ++d) {
            const float v = score[size_t(i - d)] + penalty[size_t(d)];
            if (v > top) { top = v; from[size_t(i)] = i - d; }
        }
        score[size_t(i)] = std::max(0.0f, x[size_t(i)]) * norm + top;
    }
    int end = n - 1;
    for (int i = std::max(0, n - int(lag * 1.5)); i < n; ++i)
        if (score[size_t(i)] > score[size_t(end)]) end = i;
    std::vector<int> path;
    for (int i = end; i >= 0; i = from[size_t(i)]) path.push_back(i);
    std::reverse(path.begin(), path.end());

    // The windows that do not repeat, silences, and a weak start or end hold
    // no beats: nothing is made up there.
    double mean = 0;
    for (int p : path) mean += double(std::max(0.0f, x[size_t(p)]));
    mean /= double(path.size());
    size_t first = 0, last = path.size();
    while (first < last && double(x[size_t(path[first])]) < 0.3 * mean) ++first;
    while (last > first && double(x[size_t(path[last - 1])]) < 0.3 * mean) --last;
    const double period = lag * hop;
    double spanSum = 0;
    int spans = 0, before = -2;
    for (size_t i = first; i < last; ++i) {
        const int p = path[i];
        const Win *near = nullptr;
        for (const Win &w : wins)
            if (!near || std::abs(w.start + win / 2 - p) < std::abs(near->start + win / 2 - p)) near = &w;
        if (!near || near->r < 0.15) continue;
        // An onset shows in the first window that reaches it.
        const double t = (double(p) * m_hop + m_fft - 0.75 * m_hop) / m_rate;
        bool quiet = false;
        for (const Span &s : m_silences)
            if (s.start < t - 0.6 * period && s.end > t + 0.6 * period) { quiet = true; break; }
        if (quiet || t > r.duration) continue;
        if (before == int(i) - 1) { spanSum += t - r.beats.last(); ++spans; }
        before = int(i);
        r.beats.append(t);
    }
    if (r.beats.size() < 6 || !spans) {
        r.beats.clear();
        r.confidence = std::min(r.confidence, 0.4);
        return;
    }
    r.tempo = 60.0 * spans / spanSum;
    r.beatsReliable = true;
}
