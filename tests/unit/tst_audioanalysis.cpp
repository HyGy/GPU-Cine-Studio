// AudioAnalysis: loudness, clipping, silences and beats of made-up signals
// with known answers (levels and tolerances of EBU Tech 3341 / 3342).
#include "core/AudioAnalysis.h"

#include <QElapsedTimer>
#include <QtTest>
#include <cmath>
#include <random>

using A = AudioAnalysis;
using Sig = std::vector<float>;      // interleaved

namespace {

double amp(double db) { return std::pow(10.0, db / 20.0); }
double db(double a) { return 20.0 * std::log10(a); }

void sine(Sig &s, double seconds, double dbfs, double hz = 1000, int rate = 48000, int ch = 2, double phase = 0)
{
    const size_t n = size_t(std::lround(seconds * rate));
    for (size_t i = 0; i < n; ++i)
        for (int c = 0; c < ch; ++c) s.push_back(float(amp(dbfs) * std::sin(2 * M_PI * hz * double(i) / rate + phase)));
}

A::Result run(const Sig &s, A::Options o = {}, int rate = 48000, int ch = 2, QVector<double> w = {})
{
    A a(rate, ch, w, o);
    // odd pieces, as a pipeline would give them
    for (size_t at = 0, k = 0; at < s.size() / size_t(ch); ++k) {
        const size_t n = std::min(s.size() / size_t(ch) - at, size_t(700 + 811 * (k % 7)));
        a.feed(s.data() + at * size_t(ch), qint64(n));
        at += n;
    }
    return a.finish();
}

A::Options beatsOnly() { A::Options o; o.loudness = o.clipping = false; o.beats = true; return o; }

Sig noise(double seconds, double level, int rate, unsigned seed)
{
    std::mt19937 g(seed);
    std::normal_distribution<float> d(0, float(level));
    Sig s(size_t(seconds * rate));
    for (float &v : s) v = d(g);
    return s;
}

// A 20 ms click at each time.
Sig clicks(double seconds, const std::vector<double> &times, int rate, double hz = 1500)
{
    Sig s(size_t(seconds * rate), 0.0f);
    for (double t : times)
        for (int i = 0; i < rate / 50; ++i) {
            const size_t k = size_t(std::lround(t * rate)) + size_t(i);
            if (k < s.size()) s[k] += float(0.7 * std::exp(-i / (rate * 0.005)) * std::sin(2 * M_PI * hz * i / rate));
        }
    return s;
}

std::vector<double> pulse(double from, double to, double bpm)
{
    std::vector<double> t;
    for (double at = from; at < to; at += 60.0 / bpm) t.push_back(at);
    return t;
}

double nearest(const std::vector<double> &times, double t)
{
    double best = 1e9;
    for (double x : times) best = std::min(best, std::fabs(x - t));
    return best;
}

// Syllables of uneven length with pauses, as speech has them.
Sig babble(double seconds, int rate, unsigned seed)
{
    std::mt19937 g(seed);
    std::uniform_real_distribution<double> u(0, 1);
    Sig s = noise(seconds, 0.0008, rate, seed + 1);
    double t = 0.2;
    while (t < seconds - 1) {
        const double len = 0.07 + 0.25 * u(g), f0 = 100 + 80 * u(g), f1 = 300 + 600 * u(g), f2 = 900 + 1600 * u(g), level = 0.1 + 0.3 * u(g);
        const bool hiss = u(g) < 0.3;
        for (int i = 0; i < int(len * rate); ++i) {
            const double x = double(i) / rate, env = std::sin(M_PI * x / len);
            double v = 0;
            if (hiss) v = 0.3 * (u(g) - 0.5);
            else for (int h = 1; h < 25; ++h) {
                const double f = f0 * h;
                v += std::sin(2 * M_PI * f * x) * (1 / (1 + std::pow((f - f1) / 100, 2)) + 0.6 / (1 + std::pow((f - f2) / 150, 2)));
            }
            const size_t k = size_t(t * rate) + size_t(i);
            if (k < s.size()) s[k] += float(level * env * v);
        }
        t += len * (0.8 + 0.4 * u(g));
        if (u(g) < 0.15) t += 0.15 + 0.7 * u(g);
    }
    return s;
}

} // namespace

class TstAudioAnalysis : public QObject
{
    Q_OBJECT
private slots:
    void sineLevel_data()
    {
        QTest::addColumn<int>("rate");
        QTest::addColumn<double>("level");
        for (int r : {22050, 44100, 48000, 96000, 192000})
            for (double l : {-23.0, -33.0}) QTest::addRow("%d Hz, %.0f dBFS", r, l) << r << l;
    }
    void sineLevel()
    {
        QFETCH(int, rate);
        QFETCH(double, level);
        Sig s;
        sine(s, 20, level, 1000, rate);
        const A::Result r = run(s, {}, rate);
        QVERIFY2(std::fabs(r.integrated - level) < 0.1, qPrintable(QString::number(r.integrated)));
        QVERIFY(std::fabs(r.maxMomentary - level) < 0.1 && std::fabs(r.maxShortTerm - level) < 0.1);
        QVERIFY2(std::fabs(db(r.truePeak) - level) < 0.2, qPrintable(QString::number(db(r.truePeak))));
        QVERIFY(r.range >= 0 && r.range < 0.1);
        QVERIFY(r.clipping.isEmpty() && r.silences.isEmpty());
        QCOMPARE(r.duration, 20.0);
    }
    void channels()
    {
        Sig mono, six;
        sine(mono, 10, -20, 1000, 48000, 1);
        QVERIFY(std::fabs(run(mono, {}, 48000, 1).integrated + 23.01) < 0.1);
        // EBU 3341 case 6: L R -28, C -24, LFE loud, Ls Rs -30 dBFS -> -23
        for (size_t i = 0; i < mono.size(); ++i) {
            const float v = mono[i] / float(amp(-20));
            for (double l : {-28.0, -28.0, -24.0, -10.0, -30.0, -30.0}) six.push_back(v * float(amp(l)));
        }
        QVERIFY(std::fabs(run(six, {}, 48000, 6, {1, 1, 1, 0, 1.41, 1.41}).integrated + 23.0) < 0.1);
    }
    void gates()
    {
        // EBU 3341 case 4 and 3342 cases 1 and 4
        Sig s;
        sine(s, 10, -72); sine(s, 10, -36); sine(s, 60, -23); sine(s, 10, -36); sine(s, 10, -72);
        QVERIFY(std::fabs(run(s).integrated + 23.0) < 0.1);
        s.clear();
        sine(s, 20, -20); sine(s, 20, -30);
        QVERIFY(std::fabs(run(s).range - 10.0) < 1.0);
        s.clear();
        for (double l : {-50.0, -35.0, -20.0, -35.0, -50.0}) sine(s, 20, l);
        QVERIFY(std::fabs(run(s).range - 15.0) < 1.0);
    }
    void truePeak()
    {
        // EBU 3341 case 16: the samples miss the peaks
        Sig s;
        sine(s, 2, -6, 12000, 48000, 2, M_PI / 4);
        const A::Result r = run(s);
        QVERIFY(std::fabs(db(r.samplePeak) + 9.0) < 0.05);
        QVERIFY2(db(r.truePeak) > -6.4 && db(r.truePeak) < -5.8, qPrintable(QString::number(db(r.truePeak))));
    }
    void nothing()
    {
        const Sig zero(48000 * 2 * 10, 0.0f);
        A::Options o;
        o.beats = true;
        const A::Result r = run(zero, o);
        QVERIFY(std::isinf(r.integrated) && r.range < 0 && r.truePeak == 0);
        QCOMPARE(int(r.silences.size()), 1);
        QCOMPARE(r.silences[0].end, 10.0);
        QVERIFY(r.beats.isEmpty() && r.confidence == 0);
        QCOMPARE(run({}).duration, 0.0);
    }
    void curve()
    {
        Sig s;
        sine(s, 30, -20); sine(s, 30, -40);
        A::Options o;
        o.curvePoints = 20;
        const A::Result r = run(s, o);
        QCOMPARE(int(r.curve.size()), 20);
        QCOMPARE(r.curveStep, 3.0);
        QVERIFY(std::fabs(r.curve[2] + 20) < 0.1 && std::fabs(r.curve[17] + 40) < 0.1);
    }
    void clipping()
    {
        Sig s;
        sine(s, 1, -3);
        const size_t loud = s.size();
        sine(s, 0.5, 6, 200);                     // too loud: flat tops
        for (size_t i = loud; i < s.size(); ++i) s[i] = std::clamp(s[i], -1.0f, 32767.0f / 32768.0f);
        for (size_t i = loud + 1; i < s.size(); i += 2) s[i] *= 0.2f;    // left only
        sine(s, 1, -3);
        s[1000] = s[1001] = s[1002] = s[1003] = 1.0f;    // 2 samples in each channel: no clipping
        const A::Result r = run(s);
        QCOMPARE(int(r.clipping.size()), 1);
        QVERIFY(std::fabs(r.clipping[0].start - 1.0) < 0.003 && std::fabs(r.clipping[0].end - 1.5) < 0.003);
        QCOMPARE(r.clipping[0].channels, 1u);
        QVERIFY(r.over.isEmpty());
        s.clear();
        sine(s, 1, 0);                            // touches full scale, not flat
        QVERIFY(run(s).clipping.isEmpty());
        s.clear();
        sine(s, 1, 3);                            // float: above full scale
        const A::Result f = run(s);
        QVERIFY(f.overSamples > 0 && f.over.size() == 1 && std::fabs(db(f.over[0].peak) - 3) < 0.05);
    }
    void silences()
    {
        Sig s;
        sine(s, 1, -20); sine(s, 0.4, -80); sine(s, 1, -20); sine(s, 0.75, -80); sine(s, 1, -20); s.resize(s.size() + 96000, 0.0f);
        A::Options o;
        A::Result r = run(s, o);
        QCOMPARE(int(r.silences.size()), 2);
        QVERIFY(std::fabs(r.silences[0].start - 2.4) < 0.001 && std::fabs(r.silences[0].end - 3.15) < 0.001);
        QVERIFY(std::fabs(r.silences[1].end - 5.15) < 0.001);
        o.silenceMinS = 0.3;
        QCOMPARE(int(run(s, o).silences.size()), 3);
        o.silenceDb = -90;
        QCOMPARE(int(run(s, o).silences.size()), 1);
    }

    void clickTrack_data()
    {
        QTest::addColumn<double>("bpm");
        QTest::addColumn<int>("rate");
        QTest::addColumn<double>("seconds");
        for (double b : {72.0, 97.0, 120.0, 140.0, 174.0})
            for (int r : {44100, 48000}) QTest::addRow("%.0f BPM at %d", b, r) << b << r << 60.0;
        QTest::newRow("short") << 97.0 << 48000 << 12.0;
        QTest::newRow("low rate") << 140.0 << 22050 << 30.0;
        QTest::newRow("high rate") << 140.0 << 96000 << 30.0;
    }
    void clickTrack()
    {
        QFETCH(double, bpm);
        QFETCH(int, rate);
        QFETCH(double, seconds);
        const std::vector<double> t = pulse(0.31, seconds - 0.2, bpm);
        const A::Result r = run(clicks(seconds, t, rate), beatsOnly(), rate, 1);
        QVERIFY2(r.beatsReliable, qPrintable(QString::number(r.confidence)));
        QVERIFY2(std::fabs(r.tempo / bpm - 1) < 0.01, qPrintable(QString::number(r.tempo)));
        double worst = 0, sum = 0;
        for (double b : r.beats) worst = std::max(worst, nearest(t, b));
        for (double b : r.beats) sum += b;
        QVERIFY2(worst < 0.03, qPrintable(QString::number(worst)));
        QVERIFY2(std::abs(int(r.beats.size()) - int(t.size())) <= 2, qPrintable(QString::number(r.beats.size())));
        qInfo() << "tempo" << r.tempo << "confidence" << r.confidence << "beats" << r.beats.size() << "worst" << worst;
    }
    void drums()
    {
        // kick, snare and hats with chords over noise
        const int rate = 44100;
        const double bpm = 112, sec = 40, beat = 60 / bpm;
        Sig s = noise(sec, 0.01, rate, 5);
        std::mt19937 g(3);
        std::uniform_real_distribution<float> u(-1, 1);
        for (int k = 0; k * beat / 2 < sec - 0.5; ++k) {
            const size_t at = size_t(k * beat / 2 * rate);
            for (size_t i = 0; i < size_t(rate / 5) && at + i < s.size(); ++i) {
                const double x = double(i) / rate;
                if (k % 4 == 0) s[at + i] += float(0.6 * std::exp(-x * 25) * std::sin(2 * M_PI * 60 * x));
                if (k % 4 == 2) s[at + i] += float(0.3 * std::exp(-x * 30)) * u(g);
                s[at + i] += float(0.05 * std::exp(-x * 80)) * u(g);
            }
        }
        for (size_t i = 0; i < s.size(); ++i)
            for (int h : {220, 277, 330}) s[i] += float(0.05 * std::sin(2 * M_PI * h * (1 + int(double(i) / rate / (4 * beat)) % 2 * 0.12) * double(i) / rate));
        const A::Result r = run(s, beatsOnly(), rate, 1);
        qInfo() << "tempo" << r.tempo << "confidence" << r.confidence;
        QVERIFY(r.beatsReliable && std::fabs(r.tempo / bpm - 1) < 0.01);
        for (double b : r.beats) QVERIFY(nearest(pulse(0, sec, bpm), b) < 0.03);
    }
    void musicStops()
    {
        // no beats are made up where the clicks are gone
        std::vector<double> t = pulse(0.2, 20, 120);
        const A::Result r = run(clicks(40, t, 44100), beatsOnly(), 44100, 1);
        QVERIFY(r.beatsReliable);
        for (double b : r.beats) QVERIFY(b < 20.1);
    }
    void noRhythm_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<double>("seconds");
        for (int sec : {8, 20, 60, 200}) {
            QTest::addRow("noise %d s", sec) << 0 << double(sec);
            for (int k = 1; k < 6; ++k) QTest::addRow("speech-like %d, %d s", k, sec) << k << double(sec);
            QTest::addRow("tone %d s", sec) << 6 << double(sec);
            QTest::addRow("uneven clicks %d s", sec) << 7 << double(sec);
        }
    }
    void noRhythm()
    {
        QFETCH(int, kind);
        QFETCH(double, seconds);
        const int rate = 44100;
        Sig s;
        if (kind == 0) s = noise(seconds, 0.1, rate, 1);
        else if (kind < 6) s = babble(seconds, rate, unsigned(kind * 100));
        else if (kind == 6) sine(s, seconds, -12, 440, rate, 1);
        else {
            std::mt19937 g(9);
            std::uniform_real_distribution<double> u(0.15, 1.3);
            std::vector<double> t;
            for (double at = 0.2; at < seconds; at += u(g)) t.push_back(at);
            s = clicks(seconds, t, rate);
        }
        const A::Result r = run(s, beatsOnly(), rate, 1);
        qInfo() << "confidence" << r.confidence << "tempo" << r.tempo;
        QVERIFY2(!r.beatsReliable && r.beats.isEmpty(), qPrintable(QString::number(r.confidence)));
    }
    void speed()
    {
        Sig s;
        sine(s, 60, -12, 333);
        A::Options o;
        o.beats = true;
        QElapsedTimer t;
        t.start();
        run(s, o);
        qInfo() << "60 s of stereo, everything:" << t.elapsed() << "ms";
    }
};

QTEST_APPLESS_MAIN(TstAudioAnalysis)
#include "tst_audioanalysis.moc"
