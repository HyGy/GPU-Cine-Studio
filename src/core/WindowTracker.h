#ifndef WINDOWTRACKER_H
#define WINDOWTRACKER_H

#include <QObject>
#include <QVariantMap>
#include <atomic>
#include <memory>
#include <thread>

class BackendManager;

// Colour tab, Tracker palette: follows a region of a clip's picture through its
// media file (TrackMath) on a thread of its own, with a small decoding pipeline
// away from the monitors (the thumbnails' decoder choice: nothing of a GPU in
// CPU mode). What it finds is written into the window by WindowTrackTask.qml.
class WindowTracker : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
public:
    explicit WindowTracker(QObject *parent = nullptr);
    ~WindowTracker() override;

    void setBackend(BackendManager *b) { m_backend = b; }     // the thumbnails' decoder choice

    bool running() const { return m_running; }
    double progress() const { return m_progress; }

    // job: path; from, to: the part of the media the clip shows (s); at: the time
    // the region belongs to; direction forward | reverse | both; oneFrame;
    // centre [x, y] as fractions of the picture (0, 0 = top left); region [[x, y],
    // ...] around it in picture heights (none: the whole picture); pan, tilt, zoom, rotate: what is followed. false: busy.
    // finished() comes once for every true.
    Q_INVOKABLE bool start(const QVariantMap &job);
    Q_INVOKABLE void stop();             // finished() follows with what there is

signals:
    void runningChanged();
    void progressChanged();
    // samples [{t, x, y, s, r}] in time order: media time, movement of the centre
    // in % of the picture's width / height (right, up), size factor, degrees
    // (counter-clockwise), all against `at`; stopped; lost [media times]; error
    void finished(const QVariantMap &result);

private:
    void end(const QVariantMap &result);

    BackendManager *m_backend = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::shared_ptr<std::atomic<double>> m_at = std::make_shared<std::atomic<double>>(0.0);
    bool m_running = false;
    double m_progress = 0;
    class QTimer *m_timer;
};

#endif
