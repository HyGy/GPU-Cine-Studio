#pragma once
#include <QHash>
#include <QImage>
#include <QObject>
#include <QStringList>
#include <QThreadPool>
#include <QVariantMap>
#include <atomic>
#include <functional>
#include <memory>

class AiModels;
class AiWorkerHost;
class BackendManager;
class MaskStore;
class QQuickImageProvider;
struct AiResult;

// Stabilisation tab of Logging: what is what in a picture of a recording. A model (task "picture-parts")
// names every place, a second one (task "depth") says how far it is. QML singleton "PictureParts".
//
// Parts: kKinds in the .cpp; their numbers are in the projects' corrections and do not change.
// The drawn picture: image://pictureparts/<id>/<parts shown, one bit each; + kGrid: a grid too that lies
// on the surfaces as the distances say; + kNoColours: only that>/<corrections>, the last one
// URL-encoded: "<part>=<mask name of MaskStore>", with | between them; a later one counts.
// Only in memory: a look takes a moment, and the corrections are in the project (ObjectStore.qml).
class PictureParts : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(QVariantList kinds READ kinds CONSTANT)                  // [{part, name, colour}], as they are listed
public:
    PictureParts(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent = nullptr);
    ~PictureParts() override;

    void setBackend(BackendManager *b) { m_backend = b; }               // the thumbnails' decoder choice
    QQuickImageProvider *createProvider();

    bool busy() const { return m_running; }
    int revision() const { return m_revision; }
    static QVariantList kinds();

    // The picture that is wanted now (time in s of the media); an older one that waits is forgotten.
    // parts, depth: ids of AiModels; depth "" = without distances. "" as path: none.
    Q_INVOKABLE void look(const QString &path, double time, const QString &parts, const QString &depth);
    // What is known of it: {id, depth: bool, share: [0..1 of each part]}, {error} or {}.
    Q_INVOKABLE QVariantMap at(const QString &path, double time, const QString &parts, const QString &depth) const;

    static constexpr int kGrid = 1024, kNoColours = 2048;
    struct Found {
        int w = 0, h = 0;
        std::vector<uchar> part;            // of every place, the whole picture at most 960 wide or high
        int dw = 0, dh = 0;
        std::vector<float> near;            // one over the distance, about 1 at the nearest; empty = not known
        float low = 0;                      // ... of the farthest land
    };
    // scores: [classes, h, w] of the 150 classes of ADE20K. The best class of each part counts; the
    // model's grid is coarse (128 x 128), so the line of the sky is taken from the picture itself.
    static bool name(const float *scores, int classes, int w, int h, const QImage &picture, Found *to);
    static void setDepth(const float *depth, int w, int h, Found *to);
    // corrections: part and mask (0..255, of the whole picture, any size)
    static QImage draw(const Found &f, int shown, const QList<QPair<int, QImage>> &corrections, QList<double> *share = nullptr);

    static QImage grid(const Found &f, const std::vector<uchar> &part, int shown);      // part: f.part with the corrections

signals:
    void changed();

private:
    struct Job { QString path, parts, depth; double time = 0; QString key(bool withDepth = true) const; };
    struct Entry { int id = 0; std::shared_ptr<const Found> found; QString error; QVariantList share; bool depthTried = false; };
    void pump();
    void parts(const Job &j, const QImage &picture);
    void depth(const Job &j, const QImage &picture);
    void put(const Job &j, std::shared_ptr<const Found> f, bool depthTried);
    void failed(const Job &j, const QString &why);
    void over();
    template <typename T> void background(std::function<T()> work, std::function<void(T)> then);

    AiModels *m_models;
    AiWorkerHost *m_worker;
    std::shared_ptr<MaskStore> m_store;
    BackendManager *m_backend = nullptr;
    struct Kept;                                                        // id -> Found, for the provider's threads
    std::shared_ptr<Kept> m_kept;
    QHash<QString, Entry> m_entries;
    QStringList m_order;                                                // keys, the newest last
    Job m_want;
    bool m_running = false;
    int m_next = 1, m_revision = 0;
    QThreadPool m_pool;
    std::atomic<bool> m_stop{false};
};
