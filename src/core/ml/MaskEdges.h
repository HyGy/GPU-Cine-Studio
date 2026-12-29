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

// Colour tab, Object Mask palette, "Fine edges": goes along the edge of finished masks with a model
// made for that (ViTMatte; task "mask-edges" of the catalogue): hair, motion blur, what the mask's
// own model is too coarse for. What is well inside or outside stays as it is. The result is a mask
// file of its own (MaskStore.h) beside the first one, as fine as the picture. QML singleton
// "MaskEdges".
class MaskEdges : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)        // 0..1
    Q_PROPERTY(double secondsLeft READ secondsLeft NOTIFY progressChanged)  // -1 = not known yet
public:
    MaskEdges(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent = nullptr);
    ~MaskEdges() override;

    void setBackend(BackendManager *b) { m_backend = b; }                   // the thumbnails' decoder choice

    bool running() const { return m_running; }
    double progress() const { return m_progress; }
    double secondsLeft() const { return m_left; }

    // path: the media; jobs [{file, into, before}]: a finished mask file, the new file for it, and
    // one that a stopped run left ("" = none), whose frames are taken over.
    // "" = started, else why not. finished() comes once for every start.
    Q_INVOKABLE QString start(const QString &model, const QString &path, const QVariantList &jobs);
    Q_INVOKABLE void stop();                                                // what is done stays

    // How many frames of `file` have no fine edge in `into` yet; 0 also when `file` is not there.
    Q_INVOKABLE int missing(const QString &file, const QString &into) const;

signals:
    void runningChanged();
    void progressChanged();
    void finished(const QVariantMap &r);                                    // {files, frames, stopped, note, error}

private:
    struct Work;
    void end(const QVariantMap &r);

    AiModels *m_models;
    AiWorkerHost *m_worker;
    std::shared_ptr<MaskStore> m_store;
    BackendManager *m_backend = nullptr;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<double> m_done{0};
    bool m_running = false;
    double m_progress = 0, m_left = -1;
    class QTimer *m_timer;
};
