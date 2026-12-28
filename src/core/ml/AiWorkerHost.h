#pragma once
#include "AiMessage.h"

#include <QJSValue>
#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QVariantMap>
#include <functional>

class AiModels;

struct AiResult {
    bool ok = false;
    QString error;              // plain English, when !ok
    QList<AiTensor> outputs;
    double ms = 0;              // the run alone, without loading
    bool gpu = false;
    QString device;             // the GPU that ran it (as its driver says), or "CPU"
    // Not empty when a GPU was chosen but the CPU had to do it: show this.
    QString note;               // "ran on the CPU: <reason>"
    double score = 0;           // track(): above 0 = the object is in the picture
    bool forgotten = false;     // track(): the process that followed it is gone; start again
};

// One network of a model made of several. inner: values inside it that are wanted as
// outputs too (f32), though its maker did not make them outputs.
struct AiNetwork {
    QString file;
    QStringList inner;
    // Its largest attention steps, done in `parts` on a GPU because of the video memory
    // (AttentionParts.h).
    QStringList steps;
    int heads = 0, parts = 0;
    bool rows = false;          // `heads` counts places of the picture, not heads
};

// Runs downloaded AI models (AiModels) in a process of its own
// (`gpu-cine-studio --ai-worker`, AiWorker.h). QML singleton "AiWorker".
//
// Always asynchronous, one request at a time, the others wait. The process is
// started by the first request and ends after a minute without one. It runs on
// the GPU chosen in the top bar; in CPU mode nothing of the GPU is loaded. When
// the GPU fails the same request runs on the CPU and the result says so.
class AiWorkerHost : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString deviceName READ deviceName NOTIFY deviceChanged)     // where models will run
    Q_PROPERTY(bool usesGpu READ usesGpu NOTIFY deviceChanged)
    Q_PROPERTY(int pid READ pid NOTIFY pidChanged)                          // 0 = not running
    Q_PROPERTY(int waiting READ waiting NOTIFY waitingChanged)              // requests, the running one too
public:
    using Callback = std::function<void(const AiResult &)>;
    static constexpr int kTimeoutMs = 60000;

    explicit AiWorkerHost(AiModels *models, QObject *parent = nullptr);
    ~AiWorkerHost() override;

    // C++: `inputs` must have the names, types and shapes the model reports.
    // `done` is called once, later, on the UI thread; never when `context` is
    // gone by then. timeoutMs: for loading and running together. net: which one of
    // a model made of several networks (none = its only one).
    void submit(const QString &modelId, const QList<AiTensor> &inputs, QObject *context, Callback done,
                int timeoutMs = kTimeoutMs, const QStringList &outputs = {}, const AiNetwork &net = {});

    // The next picture for an object that is being followed (SamMemory.h), with the networks
    // `nets` of the model. header: {size, mean, dev, memory, times (files), start}; pictures:
    // "picture" and, to start, "mask" (u8). The answer has "mask" and `score`.
    void track(const QString &modelId, const QList<AiNetwork> &nets, const QJsonObject &header, const QList<AiTensor> &pictures,
               QObject *context, Callback done, int timeoutMs);

    // Loads these networks of a model before they are needed, and keeps the process (else it
    // ends after a minute without work, and loading takes seconds) until keep({}) or
    // another model. Quiet: when it cannot be loaded, the first request says why.
    void keep(const QString &modelId, const QList<AiNetwork> &nets = {});

    // QML: inputs = [{name, shape: [..], data: ArrayBuffer, type: "f32"}],
    // done(result): {ok, error, ms, gpu, device, note,
    //                outputs: [{name, type, shape, data: ArrayBuffer}]}
    Q_INVOKABLE void run(const QString &modelId, const QJSValue &inputs, const QJSValue &done, int timeoutMs = kTimeoutMs);

    // Settings > AI > Models, "Test": runs it twice on made-up input; the answer
    // is shown by AiModels (testState, testText).
    Q_INVOKABLE void test(const QString &modelId);

    // The GPU of the top bar {vendors, deviceId, name} (BackendManager::aiDevice),
    // empty = CPU only. Where a model runs is AiModels::deviceFor(). Another
    // device ends the process after the running request.
    void setDevice(const QVariantMap &device);
    QString deviceName() const { return m_top.isEmpty() ? QStringLiteral("CPU") : m_top.value(QStringLiteral("name")).toString(); }
    bool usesGpu() const { return !m_top.isEmpty(); }
    int pid() const { return m_proc ? int(m_proc->processId()) : 0; }
    int waiting() const { return int(m_queue.size()) + (m_active ? 1 : 0); }

    // The program ends: the process goes at once, no callback follows.
    Q_INVOKABLE void shutdown();
    // Only with GCS_TEST_API: time without work until the process ends,
    // variables for its environment, and the adapter number to try first.
    // The next request starts a new process.
    Q_INVOKABLE void setForTests(int idleMs, const QVariantMap &environment, int adapterIndex = -1);

signals:
    void deviceChanged();
    void pidChanged();
    void waitingChanged();

private:
    struct Request {
        QString model;
        AiNetwork net;
        QString key() const { return net.file.isEmpty() ? model : model + QLatin1Char('/') + net.file; }
        QList<AiTensor> inputs;
        QStringList outputs;
        QPointer<QObject> context;
        Callback done;
        int timeoutMs = kTimeoutMs;
        bool loadOnly = false;
        QList<AiNetwork> nets;                  // track(): all of these; net is the one that is being loaded
        QJsonObject header;                     // track()
        bool test = false, again = false;       // again: started over once, the GPU was full
        // for the test
        double firstMs = 0;
        int runs = 0;
    };
    void enqueue(std::unique_ptr<Request> r);
    void pump();
    void startWorker();
    void endWorker(bool kill);
    void sendLoad();
    void sendNext();                        // what is missing is loaded, then it runs
    void sendRun();
    void send(AiMessage m);
    void read();
    void answer(const AiMessage &m);
    void workerGone(const QString &how);
    void gpuFailed(const QString &why);
    void finish(AiResult r);
    void fail(const QString &why);
    void makeTestInputs(const QJsonArray &inputs);
    bool useGpu() const;
    void loadKept();

    AiModels *m_models;
    QVariantMap m_top, m_device;            // of the top bar; of the process
    QProcess *m_proc = nullptr;
    AiMessageReader m_reader;
    QHash<QString, QString> m_loaded;       // Request::key() -> the device it runs on
    std::unique_ptr<Request> m_active;
    std::vector<std::unique_ptr<Request>> m_queue;
    QTimer m_timeout, m_idle;
    QString m_kept;                         // the model of keep()
    QList<AiNetwork> m_keptNets;
    qint64 m_nextId = 1, m_waitFor = 0;
    bool m_loading = false, m_retire = false, m_down = false, m_onGpu = false;
    QElapsedTimer m_gpuFull;                // valid: the reason was its memory, which others may give back
    QString m_gpuBad;                       // why this process runs on the CPU though a GPU is chosen
    QList<int> m_tried;                     // adapter numbers that were another GPU
    int m_adapterIndex = -1;                // the right one, once known
    QVariantMap m_testEnv;
    int m_testAdapter = -1;
};
