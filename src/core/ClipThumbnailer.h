#ifndef CLIPTHUMBNAILER_H
#define CLIPTHUMBNAILER_H

#include <QObject>
#include <QHash>
#include <QImage>
#include <QMutex>
#include <QPointer>
#include <QQuickAsyncImageProvider>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QWaitCondition>
#include <atomic>
#include <deque>
#include <memory>

class ClipThumbnailer;

// One QML image request. Created on the GUI thread by the provider, finished
// on the GUI thread (ClipThumbnailer posts the result back), so QML can
// destroy it at any time.
class ClipThumbResponse : public QQuickImageResponse
{
    Q_OBJECT
public:
    QQuickTextureFactory *textureFactory() const override;
    QString errorString() const override { return m_error; }
    void cancel() override { m_cancelled->store(true); }
    void finish(const QImage &img, const QString &error);

    std::shared_ptr<std::atomic<bool>> m_cancelled = std::make_shared<std::atomic<bool>>(false);

private:
    QImage m_image;
    QString m_error;
};

// Thumbnails of timeline clips for the Colour tab's strip, served to QML as
//   image://clipthumb/<base64url(media path)>/<ms into the media>/<width>
// (build the URL with url(); QML never composes it by hand).
//
// One background thread, one job at a time, a tiny pipeline per job
// (uridecodebin ! videoconvert ! videoscale ! appsink), accurate seek, pull
// the preroll frame. The decode device comes from setDecodePolicy() (the app
// wide "Thumbnail decoding device" setting, resolved by BackendManager):
// software by default; with a GPU device only that device's decoder factories
// are allowed through "autoplug-select" (other GPUs' are skipped) and the
// caps stay system-memory only, so the decoder downloads the small frame.
// A codec the device cannot decode falls back to a software decoder, and a
// failing hardware pipeline is retried in software (logged once). In CPU mode
// the policy is always software (nothing may use the GPU). Results are cached
// on disk under cacheDir (key = path + mtime + time + width; the device is not
// part of it, the images are equivalent).
class ClipThumbnailer : public QObject
{
    Q_OBJECT
    // <project>/.cache/thumbs; empty = no disk cache. Set from QML (Backend
    // owns the project cache dir).
    Q_PROPERTY(QString cacheDir READ cacheDir WRITE setCacheDir NOTIFY cacheDirChanged)
    // Counters since start (tests / diagnostics).
    Q_PROPERTY(int producedCount READ producedCount NOTIFY statsChanged)
    Q_PROPERTY(int diskHitCount READ diskHitCount NOTIFY statsChanged)
    Q_PROPERTY(int failedCount READ failedCount NOTIFY statsChanged)
    // Factory names of the video decoders the last decoded job used.
    Q_PROPERTY(QString lastDecoders READ lastDecoders NOTIFY statsChanged)
    // Effective decode device id ("cpu", "nvidia-0", ...) of the last policy.
    Q_PROPERTY(QString decodeDevice READ decodeDevice NOTIFY statsChanged)
public:
    explicit ClipThumbnailer(QObject *parent = nullptr);
    ~ClipThumbnailer() override;

    QString cacheDir() const;
    void setCacheDir(const QString &dir);
    int producedCount() const { return m_produced; }
    int diskHitCount() const { return m_diskHits; }
    int failedCount() const { return m_failed; }
    QString lastDecoders() const;
    QString decodeDevice() const;
    // deviceId "cpu" / empty or empty hwElements = software only; otherwise the
    // decoder factories (of that one device) that may be used. Applies to jobs
    // started afterwards.
    void setDecodePolicy(const QString &deviceId, const QStringList &hwElements);

    // "file:///x.mp4" or a plain path -> image://... URL.
    Q_INVOKABLE QString url(const QString &mediaPath, int mediaMs, int width = 160) const;

    QQuickAsyncImageProvider *createProvider();
    ClipThumbResponse *request(const QString &id);

signals:
    void cacheDirChanged();
    void statsChanged();

private:
    struct Job {
        QString path;
        qint64 ms = 0;
        int width = 160;
        QPointer<ClipThumbResponse> response;
        std::shared_ptr<std::atomic<bool>> cancelled;
    };
    class Worker : public QThread {
    public:
        explicit Worker(ClipThumbnailer *o) : m_owner(o) {}
        void run() override { m_owner->workLoop(); }
    private:
        ClipThumbnailer *m_owner;
    };

    void workLoop();
    QImage produce(const Job &job, bool *fromDisk, QString *error);
    QImage decode(const QString &path, qint64 ms, int width, QString *error, const QStringList &hwElements);
    QString cachePathFor(const QString &path, qint64 ms, int width);
    QString m_indexRoot;                          // the cache folder m_index describes (worker thread only)
    QHash<int, QHash<QString, int>> m_index;      // width -> file name -> numbered folder

    Worker m_worker{this};
    mutable QMutex m_mutex;
    QWaitCondition m_wake;
    std::deque<Job> m_queue;
    bool m_quit = false;
    QString m_cacheDir;
    QString m_lastDecoders;
    QString m_deviceId = QStringLiteral("cpu");
    QStringList m_hwElements;
    QSet<QString> m_loggedFallback;
    std::atomic<int> m_produced{0}, m_diskHits{0}, m_failed{0};
};

#endif // CLIPTHUMBNAILER_H
