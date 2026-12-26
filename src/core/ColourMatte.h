#ifndef COLOURMATTE_H
#define COLOURMATTE_H

#include <QElapsedTimer>
#include <QImage>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QQuickImageProvider>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <atomic>
#include <memory>

#include "TimelineEngine.h"

// Colour tab: the qualifier picker tools on the monitor and the Highlight view.
//
// Source picture: the selected node's INPUT (setProbe -> the grade element's
// "probe-node", TimelineEngine::copyGradeProbe), as in Resolve: the node's
// qualifier / windows select from what enters the node, so the picker must
// sample there, not in the graded picture the monitor shows (the monitor
// keeps showing the output; the click only says WHERE). Until the first probe
// picture arrives (or with no probe set) it falls back to the monitor frame,
// TimelineEngine::copyLastCanvasFrame(). Coordinates: the probe is the clip's
// own frame - it matches the monitor while the clip fills the picture.
//
// Values are the palettes' (ColourStaticStore): Resolve's 0..100 display
// scales. The hue scale is the hue bar's: 0..100 across the bar, hue degrees =
// (bar% * 3.6 + 280) mod 360.
//
// Highlight: mode "colour" (the selection in colour, the rest mid grey) or
// "bw" (the matte, white = selected), computed on a pool thread at <= 960 px
// wide, served as image://matte/<revision>. The matte is the node's key made
// by the grade element (Matte Finesse, Key palette and key links included);
// only without one it is computed here from the values.
// The key itself is the Key palette's preview: image://matte/key/<keyRevision>.
class ColourMatte : public QObject
{
    Q_OBJECT
    Q_PROPERTY(TimelineEngine *engine READ engine WRITE setEngine NOTIFY engineChanged)
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(QString mode READ mode NOTIFY revisionChanged)
    Q_PROPERTY(int keyRevision READ keyRevision NOTIFY keyChanged)
    Q_PROPERTY(QString keyNode READ keyNode NOTIFY keyChanged)
public:
    explicit ColourMatte(QObject *parent = nullptr);

    TimelineEngine *engine() const { return m_engine; }
    void setEngine(TimelineEngine *e);
    int revision() const { return m_revision; }
    QString mode() const { return m_mode; }
    int keyRevision() const { return m_keyRevision; }
    QString keyNode() const { return m_keyNode; }    // whose key it is, "" = none

    // Average colour of a (2r+1)^2 pixel box around the picture point
    // (nx, ny in 0..1 of the picture): {ok, r, g, b (0..1), hue (bar 0..100),
    // sat, lum (0..100)}.
    Q_INVOKABLE QVariantMap sample(double nx, double ny, int r = 2);
    // The ends of the picture for the auto balance: {ok, black, white} = the mean
    // colour [r, g, b] (0..1) of its darkest and of its brightest half per cent.
    Q_INVOKABLE QVariantMap levels();
    // The picker tools: q is the node's qualifier map, points [[nx, ny], ...]
    // the stroke on the picture, tool picker | pickerPlus | pickerMinus |
    // featherPlus | featherMinus. In 3D mode the stroke is added to
    // d3.strokes (pickerMinus: a subtracting one). Returns the new qualifier map (ranges of the
    // current mode switched on), q unchanged when nothing could be sampled.
    Q_INVOKABLE QVariantMap pick(const QVariantMap &q, const QVariantList &points, const QString &tool);
    // Highlight view: mode "" (off) | "colour" | "bw"; q / windows as in the
    // store. Recomputed when the values or the monitor frame change.
    Q_INVOKABLE void setHighlight(const QString &mode, const QVariantMap &q, const QVariantList &windows);
    // Matte value 0..1 at a picture point for the given values (tests, and
    // the same function the highlight uses).
    Q_INVOKABLE double matteAt(double nx, double ny, const QVariantMap &q, const QVariantList &windows);
    // Sample the INPUT of node nodeId of clip clipId (nodeId "" = off: the
    // monitor frame). Whether the current frame is a probe picture: usingProbe.
    Q_INVOKABLE void setProbe(const QString &clipId, const QString &nodeId);
    Q_INVOKABLE bool usingProbe() const { return m_frameIsProbe; }
    // The probed node's input picture, null until it is here.
    QImage inputPicture() { return grab() && m_frameIsProbe ? m_frame : QImage(); }

    QQuickImageProvider *createProvider();

    // Node thumbnails showing the node's selection (NodeThumbs::setKeys).
    Q_INVOKABLE void setThumbKeys(const QString &clipId, const QVariantList &keys);
    // The node thumbnail with its selection: matte from `input` (the node's
    // input picture), `output` in colour where selected, mid grey elsewhere -
    // the Highlight view's look. Both RGBA8888 of the same size.
    static QImage keyedThumb(const QImage &input, const QImage &output, const QVariantMap &q, const QVariantList &windows);

    struct Shared { QMutex mutex; QImage image, key; };

signals:
    void engineChanged();
    void revisionChanged();
    void keyChanged();

private:
    bool grab();
    void updateKey();
    int m_keyRevision = 0;
    QString m_keyNode;
    void poll();
    QPointer<TimelineEngine> m_engine;
    QImage m_frame;                 // last grabbed frame (RGBA8888): probe or monitor
    qint64 m_framePts = -2;         // its key: canvas pts, or -(probe rev + 10)
    bool m_frameIsProbe = false;
    QString m_probeNode;
    qint64 frameKey() const;
    QString m_mode;
    QVariantMap m_q;
    QVariantList m_windows;
    bool m_dirty = false;
    qint64 m_lastPts = -2;
    int m_revision = 0;
    std::atomic<bool> m_busy{false};
    QTimer m_timer;
    std::shared_ptr<Shared> m_shared;
};

#endif
