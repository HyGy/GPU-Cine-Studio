#pragma once
#include <QObject>
#include <QVariantMap>
#include <atomic>
#include <memory>
#include <thread>

class AiModels;
class AiWorkerHost;
class BackendManager;
class MaskStore;

// Colour tab, Object Mask palette: follows the object of a finished mask through the clip
// (one pass, SamMemory.h). QML singleton "MaskTracker". It decodes with a small pipeline of its
// own on a thread of its own; of every picture only the square around the object goes to the
// model. The masks go into the MaskStore as they are
// made, and into a file of the project now and then and when it ends.
class MaskTracker : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)        // 0..1
    Q_PROPERTY(double secondsLeft READ secondsLeft NOTIFY progressChanged)  // -1 = not known yet
    Q_PROPERTY(int track READ track NOTIFY progressChanged)                 // being made, 0 = none yet
public:
    MaskTracker(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent = nullptr);
    ~MaskTracker() override;

    void setBackend(BackendManager *b) { m_backend = b; }                   // the thumbnails' decoder choice

    bool running() const { return m_running; }
    double progress() const { return m_progress; }
    double secondsLeft() const { return m_left; }
    int track() const { return m_track; }
    Q_INVOKABLE QString file() const { return m_file; }                     // where the masks go (MaskStore), from start() on
    Q_INVOKABLE void saveEveryForTests(int ms) { m_every = ms; }

    // job: model; path; from, to: the part of the media the clip shows (s); at: the picture of
    // the mask; mask: its name in the MaskStore; direction forward | reverse | both; marks
    // [{t, mask}]: other pictures with a mask of their own, from where it goes on with that.
    // With both: backAt, backMask: the way back starts there instead, and what lies between is left as it is.
    // "" = started, else why not.
    // finished() comes once for every start.
    Q_INVOKABLE QString start(const QVariantMap &job);
    Q_INVOKABLE void stop();                                                // finished() follows with what there is

    Q_INVOKABLE QString maskAt(int track, double t) const;                  // name of its mask there, "" = none
    Q_INVOKABLE QVariantList ranges(int track) const;                       // [{from, to}] it covers

signals:
    void runningChanged();
    void progressChanged();
    // {file (MaskStore; "" = nothing), frames, stopped, lost: [media times], note, error}
    void finished(const QVariantMap &r);

private:
    struct Job;
    struct Follower;
    void end(const QVariantMap &r);

    AiModels *m_models;
    AiWorkerHost *m_worker;
    std::shared_ptr<MaskStore> m_store;
    BackendManager *m_backend = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<double> m_done{0};
    std::atomic<int> m_making{0};
    bool m_running = false;
    double m_progress = 0, m_left = -1;
    int m_track = 0;
    QString m_file;
    std::atomic<int> m_every{20000};
    class QTimer *m_timer;
};
