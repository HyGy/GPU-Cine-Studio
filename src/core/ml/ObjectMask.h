#pragma once
#include "MaskMath.h"
#include <QImage>
#include <QObject>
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
// image://objectmask/<name in MaskStore>/<grow>/<soft>/<invert 0|1>.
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
    // Replaces what was asked for this key before. result() comes later.
    Q_INVOKABLE void find(const QString &key, const QString &model, const QString &path, double time, const QVariantList &clicks,
                          const QString &base = {});
    // The palette is open with this model ("" = closed): it is loaded before the first click.
    Q_INVOKABLE void prepare(const QString &model);
    Q_INVOKABLE void cancel(const QString &key);
    Q_INVOKABLE void drop(int id);                                      // this mask is not needed any more

signals:
    void workingChanged();
    // {key, id, last (false = a first look, a better one follows), note, ms} or {key, error}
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
    std::shared_ptr<Shot> m_shot;
    JobPtr m_job, m_last;                                               // running; the last one that was finished
    QList<JobPtr> m_queue;
    QThreadPool m_pool;
    std::atomic<bool> m_stop{false};
    class QTimer *m_forget;                                             // the kept picture goes after a while
};
