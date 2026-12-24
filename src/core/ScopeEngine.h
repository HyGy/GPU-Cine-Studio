#ifndef SCOPEENGINE_H
#define SCOPEENGINE_H

#include <QElapsedTimer>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QQuickImageProvider>
#include <QTimer>
#include <QVariantMap>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>
#include <QSize>
#include <QVariantList>

#include "TimelineEngine.h"

// Colour tab scopes: waveform (Rec.709 luma), RGB parade, vectorscope
// (Rec.709 Cb/Cr) and histogram (RGB + luma) of the program monitor frame.
//
// Source: TimelineEngine::copyLastCanvasFrame() on the GUI thread (the one
// readback CPU mode allows - no GPU work of our own, so it is identical in
// CPU and GL mode). Only while `active` (Colour tab visible): a 40 ms poll
// timer that is stopped otherwise. A new frame is read when lastCanvasPtsNs()
// changed (paused/seek: right away; playing: at most every 200 ms) or when
// touch() marked the picture dirty (a grade edit re-renders the same PTS).
// Binning of every source pixel + rendering the scopes at the on-screen plot size runs on a pool thread; while it is busy the
// frame is not even read back (frames are dropped, never queued).
//
// The QImages are served to QML as image://scope/<kind>/<revision>
// (kind: waveform | parade | vectorscope | histogram | cie; QML re-binds the URL
// on revisionChanged). Graticules are drawn by QML on top.
class ScopeEngine : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(TimelineEngine *engine READ engine WRITE setEngine NOTIFY engineChanged)
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)
    // trace brightness multiplier 0.25..4 (1 = default)
    Q_PROPERTY(double brightness READ brightness WRITE setBrightness NOTIFY brightnessChanged)
    // vectorscope magnification: 1 (the circle is 1/0.78 of full chroma) or 2 (low-saturation detail)
    Q_PROPERTY(int vectorZoom READ vectorZoom WRITE setVectorZoom NOTIFY vectorZoomChanged)
    // diagnostics / tests
    Q_PROPERTY(bool polling READ polling NOTIFY activeChanged)
    Q_PROPERTY(int updateCount READ updateCount NOTIFY revisionChanged)
    Q_PROPERTY(int pollCount READ pollCount)
    Q_PROPERTY(double readbackMs READ readbackMs NOTIFY revisionChanged)
    Q_PROPERTY(double computeMs READ computeMs NOTIFY revisionChanged)
    Q_PROPERTY(double avgReadbackMs READ avgReadbackMs NOTIFY revisionChanged)
    Q_PROPERTY(double avgComputeMs READ avgComputeMs NOTIFY revisionChanged)
    Q_PROPERTY(int paradeGap READ paradeGap NOTIFY revisionChanged)
    // parade settings (Resolve's scope menu): 0 RGB, 1 YRGB, 2 YCbCr; Colorize (off = white traces);
    // Extents (trace envelope instead of the white baseline side segments); level 0..1 (0.5 = default look, 0 = black)
    Q_PROPERTY(int paradeMode READ paradeMode WRITE setParadeMode NOTIFY paradeOptionsChanged)
    Q_PROPERTY(bool paradeColorize READ paradeColorize WRITE setParadeColorize NOTIFY paradeOptionsChanged)
    Q_PROPERTY(bool paradeExtents READ paradeExtents WRITE setParadeExtents NOTIFY paradeOptionsChanged)
    Q_PROPERTY(double paradeLevel READ paradeLevel WRITE setParadeLevel NOTIFY paradeOptionsChanged)
    // layout of the last parade image: panels, columns of the trace in each panel (centred)
    Q_PROPERTY(int paradePanels READ paradePanels NOTIFY revisionChanged)
    Q_PROPERTY(int paradeTraceWidth READ paradeTraceWidth NOTIFY revisionChanged)
    Q_PROPERTY(int sourceWidth READ sourceWidth NOTIFY revisionChanged)
public:
    explicit ScopeEngine(QObject *parent = nullptr);
    ~ScopeEngine() override;

    bool active() const { return m_active; }
    void setActive(bool on);
    TimelineEngine *engine() const { return m_engine; }
    void setEngine(TimelineEngine *e);
    int revision() const { return m_revision; }
    double brightness() const { return m_brightness; }
    void setBrightness(double b);
    int vectorZoom() const { return m_vectorZoom; }
    void setVectorZoom(int z);
    bool polling() const { return m_timer.isActive(); }
    int updateCount() const { return m_updates; }
    int pollCount() const { return m_polls; }
    double readbackMs() const { return m_readbackMs; }
    double computeMs() const { return m_computeMs; }
    double avgReadbackMs() const { return m_updates ? m_readbackSum / m_updates : 0.0; }
    double avgComputeMs() const { return m_updates ? m_computeSum / m_updates : 0.0; }
    int sourceWidth() const { return m_srcW; }
    int paradeGap() const { return m_gap; }
    int paradePanels() const { return m_panels; }
    int paradeTraceWidth() const { return m_traceW; }
    int paradeMode() const { return m_pOpt.mode; }
    bool paradeColorize() const { return m_pOpt.colorize; }
    bool paradeExtents() const { return m_pOpt.extents; }
    double paradeLevel() const { return m_pOpt.level; }
    void setParadeMode(int m);
    void setParadeColorize(bool on);
    void setParadeExtents(bool on);
    void setParadeLevel(double l);

    // The picture may have changed without a new PTS (grade edit, effect
    // edit): read the next frame once it re-rendered.
    Q_INVOKABLE void touch();
    // Changes the frame before it is measured (Gallery: a still over one part of
    // it); runs on the pool thread, {} = off.
    void setOverlay(std::function<QImage(const QImage &)> f) { m_overlay = std::move(f); touch(); }
    // Pixel size of the plot the scopes are drawn in (the images are rendered
    // at that resolution, capped at 1024x512 / 512x512).
    Q_INVOKABLE void setViewSize(int w, int h);
    // Histogram lanes as vector data: 3 x 256 values 0..1 (R, G, B), each lane
    // normalised to its own peak.
    Q_INVOKABLE QVariantList histogramData() const;

    QQuickImageProvider *createProvider();

    // Test/diagnostic helper: {lit: pixels above black, meanX, meanY (centroid
    // of the lit pixels, 0..1), sum: summed channel values} of one scope image.
    Q_INVOKABLE QVariantMap imageStats(const QString &kind) const;
    // Test helper: writes one scope image (kind as in imageStats) to a PNG file.
    Q_INVOKABLE bool saveImage(const QString &kind, const QString &path) const;

    // Pure computation (also used by the tests/tools): all source pixels are binned
    // at the view resolution; builds the scope images from an RGBA8888 frame.
    struct ParadeOpts {
        int mode = 0;               // 0 RGB, 1 YRGB, 2 YCbCr
        bool colorize = true, extents = false;
        double level = 0.5;         // 0..1: 0 black, 0.5 default, 1 brightest
    };
    struct Result {
        QImage waveform, parade, vectorscope, histogram, cie;
        std::vector<float> hist;
        int width = 0, height = 0, paradeGap = 0, paradePanels = 3, paradeTrace = 0;
    };
    static Result compute(const QImage &rgba, double gain = 1.0, QSize view = QSize(512, 256), int vectorZoom = 1);
    static Result compute(const QImage &rgba, double gain, QSize view, int vectorZoom, const ParadeOpts &po);

    struct Shared {
        QMutex mutex;
        Result result;
    };

signals:
    void activeChanged();
    void engineChanged();
    void revisionChanged();
    void brightnessChanged();
    void vectorZoomChanged();
    void paradeOptionsChanged();

private:
    void poll();

    bool m_active = false;
    QPointer<TimelineEngine> m_engine;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_lastPts = -2;
    qint64 m_lastUpdateMs = -100000;
    qint64 m_dirtyMs = -1;
    std::atomic<bool> m_busy{false};
    std::shared_ptr<Shared> m_shared;
    double m_brightness = 1.0;
    int m_vectorZoom = 1;
    int m_viewW = 512, m_viewH = 256;
    int m_revision = 0;
    int m_updates = 0;
    int m_polls = 0;
    int m_srcW = 0;
    int m_gap = 0, m_panels = 3, m_traceW = 0;
    ParadeOpts m_pOpt;
    std::function<QImage(const QImage &)> m_overlay;
    double m_readbackMs = 0, m_computeMs = 0, m_readbackSum = 0, m_computeSum = 0;
};

#endif // SCOPEENGINE_H
