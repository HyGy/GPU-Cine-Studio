#pragma once
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QVariantMap>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

class AiModels;
class AiWorkerHost;
class BackendManager;
class CameraList;
struct AiResult;
struct AiTensor;

// Stabilises recordings (Stabilisation tab of Logging). QML singleton "Stabiliser".
//
// 1. The movement: a model of the task "motion" says where every place of a picture goes in the next
//    two, one of the task "depth" how far it is; StabMath.h finds the camera's way from them. That takes
//    long and is kept: another smoothing or a larger size needs only the next step.
// 2. The video: every picture drawn anew as the calm camera would have seen it, with the sound.
//
// In the project's folder, each recording with a folder of its own:
//   stabilised/versions.json                     { version: 1, versions: [...] }, written at every change
//   stabilised/<recording>-<short hash>/<recording>-stabilised-<number>.mp4, ...-full.mp4, <hash>.motion
// A version: {id, name, media, from, to, fps, width, height (of the recording), flow, depth, camera,
// smoothing, zoom, bounce, aspect, small, full (files, relative; "" = not made), motion, ...results}
class Stabiliser : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString working READ working NOTIFY changed)             // id of the version being made
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)    // 0..1
    Q_PROPERTY(QString step READ step NOTIFY progressChanged)           // what it does now, with the time left
    Q_PROPERTY(QString error READ error NOTIFY changed)                 // of the last one
    Q_PROPERTY(int revision READ revision NOTIFY changed)
public:
    Stabiliser(AiModels *models, AiWorkerHost *worker, CameraList *cameras, QObject *parent = nullptr);
    ~Stabiliser() override;
    void setBackend(BackendManager *b) { m_backend = b; }

    bool busy() const { return m_running; }
    QString working() const { return m_working; }
    double progress() const { return m_progress; }
    QString step() const { return m_step; }
    QString error() const { return m_error; }
    int revision() const { return m_revision; }

    Q_INVOKABLE void openProject(const QString &dir);
    // A new version. wish: media, from, to, fps, width, height, flow, depth (model ids), camera (id of
    // CameraList, "" = the lens is calculated too), smoothing, zoom, bounce (0..1), aspect ("16:9" | "").
    // Returns "" or why not.
    Q_INVOKABLE QString start(const QVariantMap &wish);
    Q_INVOKABLE QString makeFull(const QString &id);                    // the same movement in full size
    Q_INVOKABLE void cancel();
    Q_INVOKABLE QVariantList versions(const QString &media) const;      // the oldest first; small, full: whole paths
    Q_INVOKABLE QVariantMap versionOf(const QString &file) const;       // whose small or full video it is, or {}
    Q_INVOKABLE void rename(const QString &id, const QString &name);
    Q_INVOKABLE void remove(const QString &id);                         // with its files
    Q_INVOKABLE void relink(const QVariantMap &moved);                  // old path -> new path

signals:
    void changed();
    void progressChanged();
    void made(const QString &id, const QString &file);

private:
    struct Job;
    struct Answer;
    void run(const std::shared_ptr<Job> &j);
    void analyse(Job &j);
    void write(Job &j);
    std::shared_ptr<Answer> ask(const QString &model, const std::vector<AiTensor> &inputs);
    std::shared_ptr<AiResult> wait(const std::shared_ptr<Answer> &a);
    void say(const QString &what, double part, double from, double to);
    void launch(const std::shared_ptr<Job> &j);
    void over(const std::shared_ptr<Job> &j, const QString &why);
    QList<QJsonObject> load() const;
    QString save(const QList<QJsonObject> &l);
    QString whole(const QString &relative) const { return relative.isEmpty() ? QString() : m_dir + QLatin1Char('/') + relative; }

    AiModels *m_models;
    AiWorkerHost *m_worker;
    CameraList *m_cameras;
    BackendManager *m_backend = nullptr;
    QString m_dir;                                                      // <project>/stabilised, "" = no project
    bool m_running = false;
    QString m_working, m_step, m_error;
    double m_progress = 0;
    int m_revision = 0;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<qint64> m_told{0};
    QElapsedTimer m_clock;
};
