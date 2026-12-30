#pragma once
#include "MaskMath.h"
#include <QImage>
#include <QObject>
#include <QSet>
#include <QThreadPool>
#include <QVariantMap>
#include <atomic>
#include <memory>

class AiModels;
class AiWorkerHost;
class BackendManager;
class MaskStore;
class QQuickImageProvider;
struct AiResult;
struct AiTensor;

// Colour tab, Object Mask palette: clicks on one picture of a clip -> the mask of the
// object there. QML singleton "ObjectMask"; the masks are pictures of
// image://objectmask/<name in MaskStore, URL-encoded>/<grow>/<soft>/<invert 0|1>
// (or <invert>-<rrggbb>: in this colour).
// The files of finished masks (MaskStore.h) are managed here too.
//
// The model looks at the whole picture first, then again at a square around what it
// found, so that a small object has its full detail. The last picture is kept as the
// model sees it: a further click on it takes only a moment.
class ObjectMask : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString working READ working NOTIFY workingChanged)      // key of the mask being made, "" = none
    Q_PROPERTY(QStringList asked READ asked NOTIFY workingChanged)      // of all being made or waiting, from the click on
public:
    ObjectMask(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent = nullptr);
    ~ObjectMask() override;

    void setBackend(BackendManager *b) { m_backend = b; }               // the thumbnails' decoder choice
    QQuickImageProvider *createProvider();

    QString working() const;
    QStringList asked() const;

    // key: names the mask; model: an id of AiModels; path, time: which picture (s, media);
    // clicks [{x, y, add}] in the order they were made, x, y 0..1 in the picture.
    // base: a finished mask of this picture (MaskStore) that the clicks correct: + only adds to
    // it, - only takes away; "" = the clicks find the object.
    // file, gap: where the mask goes (newFile()), and how long a frame is (s).
    // Replaces what was asked for this key before. result() comes later.
    Q_INVOKABLE void find(const QString &key, const QString &model, const QString &path, double time, const QVariantList &clicks,
                          const QString &base, const QString &file, double gap);
    // The palette is open with this model ("" = closed): it is loaded before the first click.
    Q_INVOKABLE void prepare(const QString &model);
    Q_INVOKABLE void cancel(const QString &key);
    Q_INVOKABLE void drop(int id);                                      // this first look is not needed any more

    // The project's objects are in masks/objects.json (ObjectFile.h). inProject: JSON of those in a project file
    // of before. -> {objects: JSON, problem}
    Q_INVOKABLE QVariantMap openProject(const QString &dir, const QString &inProject);
    // At every change. tracking: JSON of {media, id, file} while one runs, or "". -> "" or why not
    Q_INVOKABLE QString saveObjects(const QString &objects, const QString &tracking);
    // The tracked masks made of a file of this name that no object uses any more (used: as for usage()):
    // [{file, from, to, frames, when, picture (a name in MaskStore, from its middle)}], the newest first
    Q_INVOKABLE QVariantList lost(const QString &media, const QString &used) const;
    Q_INVOKABLE bool copyTo(const QString &newProjectDir);              // Save As
    // of a mask: {x, y, w, h} its box and the share of the picture it takes, all 0..1; {} = there is none
    Q_INVOKABLE QVariantMap extent(const QString &name) const;
    Q_INVOKABLE QString newFile(const QString &media) const;            // relative to the project
    Q_INVOKABLE bool has(const QString &file) const;
    // Of a node's files (the later one counts): the name of the mask at media time t, "" = none; the parts they cover [{from, to}]
    Q_INVOKABLE QString maskAt(const QStringList &files, double t) const;
    Q_INVOKABLE QVariantList ranges(const QStringList &files) const;
    // Where the object is, from media time `from` to `to`: [{t, x, y, size}] in time order; x, y the middle of
    // its area, 0..1 in the picture; size the root of the share of the picture it takes. Frames without it are left out.
    Q_INVOKABLE QVariantList motion(const QStringList &files, double from, double to) const;
    // For the cache lists (as CacheManager::cacheUsage). used: a text in which the names of the files still needed are.
    Q_INVOKABLE QVariantMap usage(const QString &used) const;
    Q_INVOKABLE bool forget(const QString &key, const QString &used);   // key: a media name, "unused", "" = all

signals:
    void workingChanged();
    // {key, id, last: false, note, ms}: a first look, a better one follows; {key, file, last: true, note, ms}; {key, file, error}
    void result(const QVariantMap &r);

private:
    struct Shot;
    struct Job;
    using JobPtr = std::shared_ptr<Job>;
    void pump();
    void step(const JobPtr &j);                                         // the next click of the job
    void encode(const JobPtr &j, bool cut, std::function<void()> then);
    void decode(const JobPtr &j, bool cut, const QList<MaskMath::Click> &clicks, const QList<QPointF> &frame, std::function<void(const AiResult &)> then);
    void takeAway(const JobPtr &j, const MaskMath::Mask &otherwise);
    void take(const JobPtr &j);
    void choose(const JobPtr &j);
    void publish(const JobPtr &j, bool last);
    void end(const JobPtr &j, const QString &error);
    bool stale(const JobPtr &j);
    template <typename T> void background(std::function<T()> work, std::function<void(T)> then);

    AiModels *m_models;
    AiWorkerHost *m_worker;
    BackendManager *m_backend = nullptr;
    std::shared_ptr<MaskStore> m_store;
    QSet<QString> m_seen;                                               // ids of the objects this window has had
    QByteArray m_saved;                                                 // what is in the file
    std::shared_ptr<Shot> m_shot;
    JobPtr m_job, m_last;                                               // running; the last one that was finished
    QList<JobPtr> m_queue;
    QThreadPool m_pool;
    std::atomic<bool> m_stop{false};
    class QTimer *m_forget;                                             // the kept picture goes after a while
};
