#ifndef AUDIOANALYSIS_H
#define AUDIOANALYSIS_H

#include <QVector>
#include <QtGlobal>
#include <complex>
#include <vector>

// Measures sound that is fed in piece by piece (Qt Core only, no GStreamer;
// unit-tested in tests/unit/tst_audioanalysis):
//  - loudness by ITU-R BS.1770-4 / EBU R128: K weighting, 400 ms blocks with
//    the -70 LUFS and -10 LU gates; loudness range by EBU Tech 3342 (3 s
//    windows, -20 LU gate, 10th to 95th percentile); true peak from a 4 times
//    (2 times from 96 kHz) oversampled signal;
//  - clipping: 3 or more samples in a row at full scale in one channel;
//  - silences: every channel below a level for a minimum time;
//  - beats: onset strength in 40 bands, tempo by autocorrelation in windows,
//    beat times by dynamic programming (D. Ellis, "Beat Tracking by Dynamic
//    Programming", 2007). Sound without a steady pulse gives beats.reliable
//    false and no beat times.
class AudioAnalysis
{
public:
    struct Options {
        bool loudness = true, clipping = true, silences = true, beats = false;
        double silenceDb = -50;      // dBFS
        double silenceMinS = 0.5;
        int curvePoints = 60;        // at most; 0 = no curve
    };
    struct Span {
        double start = 0, end = 0;   // seconds from the first sample
        double peak = 0;             // linear
        quint32 channels = 0;        // bit per channel
        qint64 samples = 0;
    };
    struct Result {
        double duration = 0;
        // -infinity = too short or below the absolute gate
        double integrated = 0, maxMomentary = 0, maxShortTerm = 0;
        double range = -1;           // LU, < 0 = too short
        double truePeak = 0, samplePeak = 0;   // linear
        double curveStep = 0;        // seconds
        QVector<double> curve;       // LUFS, -infinity in silence
        QVector<Span> clipping;
        QVector<Span> over;          // above full scale (float input only)
        qint64 overSamples = 0;
        QVector<Span> silences;
        bool listsCut = false;       // more spans than kMaxSpans
        double tempo = 0;            // BPM, 0 = none found
        double confidence = 0;       // 0..1
        bool beatsReliable = false;
        QVector<double> beats;       // seconds
    };
    static constexpr int kMaxSpans = 20000;
    static constexpr double kReliable = 0.5;   // confidence from which beat times are given

    // weights: per channel, BS.1770 (1 front, 1.41 surround, 0 LFE).
    AudioAnalysis(int rate, int channels, const QVector<double> &weights, const Options &opt);
    void feed(const float *interleaved, qint64 frames);
    void feedSilence(qint64 frames);
    qint64 frames() const { return m_frames; }
    Result finish();

private:
    struct Biquad { double b0, b1, b2, a1, a2; };
    struct Run { qint64 start = 0; qint64 count = 0; int sign = 0; float peak = 0; };
    void kWeight(const float *x, qint64 n);
    void truePeak(const float *x, qint64 n);
    void clips(const float *x, qint64 n);
    void silence(const float *x, qint64 n);
    void onsets(const float *x, qint64 n);
    void onsetFrame();
    void endRun(int ch, qint64 end);
    void addSpan(QVector<Span> &list, qint64 start, qint64 end, float peak, int ch, qint64 samples);
    void finishLoudness(Result &r) const;
    void finishBeats(Result &r) const;

    int m_rate, m_ch;
    QVector<double> m_weights;
    Options m_opt;
    qint64 m_frames = 0;

    // loudness
    Biquad m_shelf, m_high;
    std::vector<double> m_z;              // 4 per channel
    int m_blockLen, m_blockPos = 0;
    double m_blockSum = 0;
    std::vector<double> m_blocks;         // weighted mean square of 100 ms each
    float m_peak = 0, m_true = 0;
    int m_over = 4;
    std::vector<std::vector<float>> m_phases;   // interpolation filter, a list per phase
    float m_bound = 1;                    // the most the filter can amplify
    std::vector<float> m_hist;            // last taps of every channel, interleaved

    // clipping
    std::vector<Run> m_runs, m_overRuns;
    QVector<Span> m_clipSpans, m_overSpans;
    qint64 m_overSamples = 0;
    bool m_cut = false;

    // silences
    float m_silent;
    qint64 m_silentFrom = 0;
    bool m_isSilent = false;
    QVector<Span> m_silences;

    // beats
    int m_fft = 1024, m_hop = 256;
    std::vector<float> m_mono, m_window;
    std::vector<std::complex<float>> m_fftBuf, m_twiddle;
    std::vector<int> m_bandOf;            // FFT bin -> band, -1 = none
    std::vector<int> m_bandSize;
    std::vector<float> m_last;            // log energy of the last frame per band
    std::vector<float> m_onset;
    int m_bands = 0;
};

#endif // AUDIOANALYSIS_H
