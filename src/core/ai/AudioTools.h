#ifndef AUDIOTOOLS_H
#define AUDIOTOOLS_H

#include "ToolCall.h"
#include "core/AudioAnalysis.h"

#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QThread>
#include <QVariantList>
#include <QWaitCondition>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>

class BackendManager;
class EditCommands;
class TimelineQueries;
class ToolRegistry;
class QQmlEngine;
typedef struct _GstElement GstElement;

// The analyze_audio tool: loudness, clipping, silences and beats
// (AudioAnalysis.h) of a bin file, a clip's part of its file, or the mix of the
// active timeline.
//
// Never touches the live pipeline: a file is read by a small pipeline of its
// own; the mix is built from the clip list the export takes, with the code a
// "timeline" clip uses (NestedSource::audioTimeline(), sound only: no video
// decoder is opened), and mixed as float so that levels above full scale show.
// Building it needs the GUI thread, everything else runs in one low priority
// thread, one job at a time, nothing goes to a sound device.
//
// Results are kept in <project>/.cache/audio-analysis/<file|mix>/<n>/, 1000
// files per numbered folder. Key: file + size + time (every file of a mix) +
// the clip list + the parameters.
class AudioTools : public QObject
{
    Q_OBJECT
public:
    AudioTools(EditCommands *edit, TimelineQueries *queries, QQmlEngine *engine, QObject *root, QObject *parent = nullptr);
    ~AudioTools() override;

    void registerTools(ToolRegistry *registry);

private:
    using Done = std::function<void(const QJsonObject &)>;
    struct Job {
        QString file;                      // a file ...
        GstElement *pipeline = nullptr;    // ... or the mix, made on the GUI thread
        double from = 0, to = -1;          // seconds; to < 0 = the end
        bool pad = false;                  // silence up to `to` where the sound is shorter
        AudioAnalysis::Options options;
        QString cacheFile;
        std::shared_ptr<std::atomic<bool>> cancelled;
        std::function<void(double, const QString &)> progress;
        std::function<void(const QJsonObject &raw, const QString &error)> finished;   // GUI thread
    };
    class Worker : public QThread {
    public:
        explicit Worker(AudioTools *o) : m_owner(o) {}
        void run() override { m_owner->workLoop(); }
    private:
        AudioTools *m_owner;
    };

    void analyze(const QJsonObject &args, const CallContext &ctx, Done done);
    GstElement *buildMix(const QVariantList &clips, QJsonArray *warnings, QString *error);
    BackendManager *backend() const;
    void workLoop();
    QJsonObject measure(Job &job, QString *error);

    QPointer<EditCommands> m_edit;
    TimelineQueries *m_queries;
    QPointer<QQmlEngine> m_engine;
    QPointer<QObject> m_root;
    Worker m_worker{this};
    QMutex m_mutex;
    QWaitCondition m_wake;
    std::deque<std::shared_ptr<Job>> m_queue;
    std::shared_ptr<Job> m_current;
    std::atomic<bool> m_quit{false};
};

#endif // AUDIOTOOLS_H
