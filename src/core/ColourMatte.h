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

// Colour tab, Qualifier / Window round (2026-12-19): the picker tools on the
// monitor and the Highlight view, before the qualifier and the windows are
// part of the grade.
//
// Source picture: TimelineEngine::copyLastCanvasFrame() - the frame the
// monitor shows (the readback CPU mode allows, as the scopes). Until the
// engine keys, that is the GRADED output, not the node's input; with the
// qualifier values outside the grade the two only differ by what other nodes
// do. When the qualifier moves into the engine, the picker and the matte come
// from the node's input there and this class keeps only the parameter maths.
//
// Values are the palettes' (ColourStaticStore): Resolve's 0..100 display
// scales. The hue scale is the hue bar's: 0..100 across the bar, hue degrees =
// (bar% * 3.6 + 280) mod 360.
//
// Highlight: mode "colour" (the selection in colour, the rest mid grey) or
// "bw" (the matte, white = selected), computed on a pool thread at <= 960 px
// wide, served as image://matte/<revision>.
class ColourMatte : public QObject
{
    Q_OBJECT
    Q_PROPERTY(TimelineEngine *engine READ engine WRITE setEngine NOTIFY engineChanged)
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)
    Q_PROPERTY(QString mode READ mode NOTIFY revisionChanged)
public:
    explicit ColourMatte(QObject *parent = nullptr);

    TimelineEngine *engine() const { return m_engine; }
    void setEngine(TimelineEngine *e);
    int revision() const { return m_revision; }
    QString mode() const { return m_mode; }

    // Average colour of a (2r+1)^2 pixel box around the picture point
    // (nx, ny in 0..1 of the picture): {ok, r, g, b (0..1), hue (bar 0..100),
    // sat, lum (0..100)}.
    Q_INVOKABLE QVariantMap sample(double nx, double ny, int r = 2);
    // The picker tools: q is the node's qualifier map, points [[nx, ny], ...]
    // the stroke on the picture, tool picker | pickerPlus | pickerMinus |
    // featherPlus | featherMinus. Returns the new qualifier map (ranges of the
    // current mode switched on), q unchanged when nothing could be sampled.
    Q_INVOKABLE QVariantMap pick(const QVariantMap &q, const QVariantList &points, const QString &tool);
    // Highlight view: mode "" (off) | "colour" | "bw"; q / windows as in the
    // store. Recomputed when the values or the monitor frame change.
    Q_INVOKABLE void setHighlight(const QString &mode, const QVariantMap &q, const QVariantList &windows);
    // Matte value 0..1 at a picture point for the given values (tests, and
    // the same function the highlight uses).
    Q_INVOKABLE double matteAt(double nx, double ny, const QVariantMap &q, const QVariantList &windows);

    QQuickImageProvider *createProvider();

    struct Shared { QMutex mutex; QImage image; };

signals:
    void engineChanged();
    void revisionChanged();

private:
    bool grab();
    void poll();
    QPointer<TimelineEngine> m_engine;
    QImage m_frame;                 // last grabbed monitor frame (RGBA8888)
    qint64 m_framePts = -2;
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
