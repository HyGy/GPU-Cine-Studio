#include "AiWorkerHost.h"
#include "AiModels.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonArray>
#include <QProcessEnvironment>
#include <QtEndian>
#include <QtQml>
#include <algorithm>

AiWorkerHost::AiWorkerHost(AiModels *models, QObject *parent) : QObject(parent), m_models(models)
{
    m_timeout.setSingleShot(true);
    m_idle.setSingleShot(true);
    m_idle.setInterval(60000);
    connect(&m_timeout, &QTimer::timeout, this, [this]() {
        const int s = m_active ? m_active->timeoutMs / 1000 : 0;
        endWorker(true);
        fail(QStringLiteral("The model did not answer within %1 s and was stopped.").arg(s));
    });
    connect(&m_idle, &QTimer::timeout, this, [this]() { endWorker(false); });
    // Another device for some model: the video memory is given back at once.
    connect(m_models, &AiModels::devicesChanged, this, [this]() {
        m_retire = true;
        if (!m_active) endWorker(false);
        loadKept();
    });
    // Deleted or downloaded again: the process may still have the old file.
    connect(m_models, &AiModels::filesChanged, this, [this](const QString &id) {
        const QStringList loaded = m_loaded.keys();
        if (std::none_of(loaded.begin(), loaded.end(), [&id](const QString &k) { return k == id || k.startsWith(id + QLatin1Char('/')); })) return;
        m_retire = true;
        if (!m_active) endWorker(false);
        loadKept();
    });
}

AiWorkerHost::~AiWorkerHost() { shutdown(); }

void AiWorkerHost::shutdown()
{
    m_down = true;
    m_queue.clear();
    m_active.reset();
    m_timeout.stop();
    endWorker(true);
}

void AiWorkerHost::setForTests(int idleMs, const QVariantMap &environment, int adapterIndex)
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API")) return;
    m_idle.setInterval(idleMs);
    m_testEnv = environment;
    m_adapterIndex = m_testAdapter = adapterIndex;
    m_retire = true;
    if (!m_active) endWorker(false);
}

void AiWorkerHost::setDevice(const QVariantMap &device)
{
    if (device == m_top) return;
    m_top = device;
    emit deviceChanged();
}

// ---- requests --------------------------------------------------------------

void AiWorkerHost::submit(const QString &modelId, const QList<AiTensor> &inputs, QObject *context, Callback done,
                          int timeoutMs, const QStringList &outputs, const AiNetwork &net)
{
    auto r = std::make_unique<Request>();
    r->model = modelId;
    r->net = net;
    r->inputs = inputs;
    r->outputs = outputs;
    r->context = context ? context : this;
    r->done = std::move(done);
    r->timeoutMs = timeoutMs;
    enqueue(std::move(r));
}

void AiWorkerHost::track(const QString &modelId, const QList<AiNetwork> &nets, const QJsonObject &header, const QList<AiTensor> &pictures,
                         QObject *context, Callback done, int timeoutMs)
{
    auto r = std::make_unique<Request>();
    r->model = modelId;
    r->nets = nets;
    r->net = nets.value(0);
    r->header = header;
    r->inputs = pictures;
    r->context = context ? context : this;
    r->done = std::move(done);
    r->timeoutMs = timeoutMs;
    enqueue(std::move(r));
}

void AiWorkerHost::keep(const QString &modelId, const QList<AiNetwork> &nets)
{
    m_kept = modelId;
    m_keptNets = nets;
    m_queue.erase(std::remove_if(m_queue.begin(), m_queue.end(), [](const auto &r) { return r->loadOnly; }), m_queue.end());
    if (!m_kept.isEmpty()) loadKept();
    else if (!m_active && m_proc) m_idle.start();
}

void AiWorkerHost::loadKept()
{
    if (m_kept.isEmpty() || !m_models->isReady(m_kept)) return;
    for (const AiNetwork &n : std::as_const(m_keptNets)) {
        auto r = std::make_unique<Request>();
        r->model = m_kept;
        r->net = n;
        r->context = this;
        r->timeoutMs = 300000;
        r->loadOnly = true;
        enqueue(std::move(r));
    }
}

void AiWorkerHost::run(const QString &modelId, const QJSValue &inputs, const QJSValue &done, int timeoutMs)
{
    QList<AiTensor> list;
    const int n = inputs.property(QStringLiteral("length")).toInt();
    for (int i = 0; i < n; ++i) {
        const QJSValue o = inputs.property(quint32(i));
        AiTensor t;
        t.name = o.property(QStringLiteral("name")).toString();
        t.type = o.hasProperty(QStringLiteral("type")) ? o.property(QStringLiteral("type")).toString() : QStringLiteral("f32");
        const QJSValue shape = o.property(QStringLiteral("shape"));
        for (int k = 0; k < shape.property(QStringLiteral("length")).toInt(); ++k) t.shape << qint64(shape.property(quint32(k)).toNumber());
        t.data = o.property(QStringLiteral("data")).toVariant().toByteArray();
        list << t;
    }
    submit(modelId, list, this, [this, done](const AiResult &r) {
        QJSEngine *js = qjsEngine(this);
        if (!js || !done.isCallable()) return;
        QJSValue o = js->newObject();
        o.setProperty(QStringLiteral("ok"), r.ok);
        o.setProperty(QStringLiteral("error"), r.error);
        o.setProperty(QStringLiteral("ms"), r.ms);
        o.setProperty(QStringLiteral("gpu"), r.gpu);
        o.setProperty(QStringLiteral("device"), r.device);
        o.setProperty(QStringLiteral("note"), r.note);
        QJSValue outs = js->newArray(uint(r.outputs.size()));
        for (int i = 0; i < r.outputs.size(); ++i) {
            const AiTensor &t = r.outputs[i];
            QJSValue one = js->newObject();
            one.setProperty(QStringLiteral("name"), t.name);
            one.setProperty(QStringLiteral("type"), t.type);
            QJSValue shape = js->newArray(uint(t.shape.size()));
            for (int k = 0; k < t.shape.size(); ++k) shape.setProperty(quint32(k), double(t.shape[k]));
            one.setProperty(QStringLiteral("shape"), shape);
            one.setProperty(QStringLiteral("data"), js->toScriptValue(t.data));
            outs.setProperty(quint32(i), one);
        }
        o.setProperty(QStringLiteral("outputs"), outs);
        const QJSValue err = QJSValue(done).call({o});
        if (err.isError()) qWarning().noquote() << "AiWorker.run callback:" << err.toString();
    }, timeoutMs);
}

void AiWorkerHost::test(const QString &modelId)
{
    auto r = std::make_unique<Request>();
    r->model = modelId;
    r->context = this;
    r->test = true;
    m_models->setTest(modelId, QStringLiteral("running"), QStringLiteral("Testing..."));
    enqueue(std::move(r));
}

void AiWorkerHost::enqueue(std::unique_ptr<Request> r)
{
    if (m_down) return;
    m_queue.push_back(std::move(r));
    emit waitingChanged();
    // Later, so that `done` never runs inside submit().
    QMetaObject::invokeMethod(this, [this]() { pump(); }, Qt::QueuedConnection);
}

void AiWorkerHost::pump()
{
    if (m_active || m_queue.empty() || m_down) return;
    m_active = std::move(m_queue.front());
    m_queue.erase(m_queue.begin());
    if (!m_active->context) { m_active.reset(); emit waitingChanged(); pump(); return; }
    m_idle.stop();
    m_tried.clear();
    // (a test shows the first run too, and tries the GPU again when it had failed)
    if (m_retire || m_active->test) endWorker(false);
    // The GPU was full a while ago: perhaps it no longer is, and the CPU takes many times as long.
    if (m_gpuFull.isValid() && m_gpuFull.elapsed() > 15000) endWorker(false);
    const QVariantMap device = m_models->deviceFor(m_active->model);
    if (device != m_device) {           // a process can use only one
        endWorker(false);
        m_device = device;
        m_adapterIndex = m_testAdapter;
    }
    if (m_models->filePath(m_active->model, m_active->net.file).isEmpty()) {
        fail(QStringLiteral("The model is not downloaded (Settings > AI > Models)."));
        return;
    }
    m_timeout.start(m_active->timeoutMs);
    sendNext();
}

void AiWorkerHost::finish(AiResult r)
{
    m_timeout.stop();
    m_waitFor = 0;
    const std::unique_ptr<Request> rq = std::move(m_active);
    if (!rq) return;
    if (r.ok) {
        r.gpu = m_onGpu;
        r.device = m_onGpu ? m_loaded.value(rq->key()) : QStringLiteral("CPU");
        if (!m_onGpu && !m_gpuBad.isEmpty()) r.note = QStringLiteral("ran on the CPU: ") + m_gpuBad;
    }
    if (m_retire) endWorker(false);
    if (m_queue.empty() && m_proc && m_kept.isEmpty()) m_idle.start();
    if (rq->test) {
        const auto s = [](double ms) { return QString::number(ms / 1000, 'f', ms < 100 ? 3 : 2) + QStringLiteral(" s"); };
        m_models->setTest(rq->model, r.ok ? QStringLiteral("ok") : QStringLiteral("failed"),
            !r.ok ? r.error
            : QStringLiteral("Works on %1, %2; first run %3%4")
              .arg(r.gpu ? r.device : QStringLiteral("the CPU"), s(r.ms), s(rq->firstMs),
                   r.note.isEmpty() ? QString() : QStringLiteral(". It ") + r.note));
    } else if (rq->context && rq->done) {
        rq->done(r);
    }
    emit waitingChanged();
    QMetaObject::invokeMethod(this, [this]() { pump(); }, Qt::QueuedConnection);
}

void AiWorkerHost::fail(const QString &why)
{
    AiResult r;
    r.error = why;
    finish(r);
}

// ---- the process -----------------------------------------------------------

bool AiWorkerHost::useGpu() const
{
    return !m_device.isEmpty() && m_gpuBad.isEmpty()
           && !m_models->libraryPath(m_active->model, QStringLiteral("gpu")).isEmpty();
}

void AiWorkerHost::startWorker()
{
    m_reader = AiMessageReader();
    m_loaded.clear();
    m_retire = false;
    m_proc = new QProcess(this);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("ORT_DISABLE_TELEMETRY"), QStringLiteral("1"));
    for (auto it = m_testEnv.cbegin(); it != m_testEnv.cend(); ++it) env.insert(it.key(), it.value().toString());
    m_proc->setProcessEnvironment(env);
    m_proc->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(m_proc, &QProcess::readyReadStandardOutput, this, &AiWorkerHost::read);
    connect(m_proc, &QProcess::started, this, &AiWorkerHost::pidChanged);
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) workerGone(QStringLiteral("cannot be started: ") + m_proc->errorString());
    });
    connect(m_proc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        read();         // an answer may have come just before
        if (m_proc) workerGone(status == QProcess::CrashExit ? QStringLiteral("stopped unexpectedly (signal %1)").arg(code)
                                                             : QStringLiteral("ended unexpectedly (code %1)").arg(code));
    });
    m_proc->start(QCoreApplication::applicationFilePath(), {QStringLiteral("--ai-worker")});
}

// kill = false: it ends by itself as soon as it sees that its input is closed.
void AiWorkerHost::endWorker(bool kill)
{
    m_idle.stop();
    m_loaded.clear();
    m_retire = false;
    m_gpuBad.clear();
    m_gpuFull.invalidate();
    m_onGpu = false;
    if (!m_proc) return;
    QProcess *p = m_proc;
    m_proc = nullptr;
    p->disconnect(this);
    if (p->state() == QProcess::NotRunning) {
        p->deleteLater();
    } else {
        // (deleting a running QProcess would wait for it)
        connect(p, &QProcess::finished, p, &QObject::deleteLater);
        connect(p, &QProcess::errorOccurred, p, [p](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) p->deleteLater(); });
        if (kill) p->kill();
        else p->closeWriteChannel();
    }
    emit pidChanged();
}

void AiWorkerHost::workerGone(const QString &how)
{
    const bool gpu = m_onGpu;
    qWarning().noquote() << "AiWorker: the process" << how;
    endWorker(true);
    if (!m_active) return;
    if (gpu) gpuFailed(QStringLiteral("the AI process ") + how);
    else fail(QStringLiteral("The AI process %1. The next try starts a new one.").arg(how));
}

// The same request again, on the CPU, in a new process.
void AiWorkerHost::gpuFailed(const QString &why)
{
    qWarning().noquote() << "AiWorker: the GPU cannot be used:" << why;
    endWorker(true);
    // (how the GPU plugin reports a buffer it got no memory for)
    const bool full = why.contains(QLatin1String("is invalid due to a previous error")) || why.contains(QLatin1String("OUT_OF_DEVICE_MEMORY"));
    if (full && !m_active->again) {     // an empty process has more room than the one that was at work
        m_active->again = true;
        m_timeout.start(m_active->timeoutMs);
        sendLoad();
        return;
    }
    if (m_active->loadOnly) { fail(why); return; }      // whoever needs it tries again
    if (full) m_gpuFull.start();
    m_gpuBad = full ? QStringLiteral("there is not enough free video memory for this model") : why;
    const QVariantMap half = m_models->item(m_active->model) ? m_models->item(m_active->model)->property("half").toMap() : QVariantMap();
    if (full && half.value(QStringLiteral("uses")) == QLatin1String("original"))
        m_gpuBad += half.value(QStringLiteral("made")).toBool() ? QStringLiteral(" (choose its faster version in Settings > AI > Models)")
                                                                : QStringLiteral(" (make its faster version in Settings > AI > Models)");
    sendLoad();
}

void AiWorkerHost::sendNext()
{
    for (const AiNetwork &n : std::as_const(m_active->nets)) {
        m_active->net = n;
        if (!m_loaded.contains(m_active->key())) break;
    }
    if (!m_loaded.contains(m_active->key())) sendLoad();
    else if (m_active->loadOnly) finish({});
    else sendRun();
}

// ---- messages --------------------------------------------------------------

void AiWorkerHost::send(AiMessage m)
{
    if (!m_proc) startWorker();
    m_waitFor = m_nextId++;
    m.header[QStringLiteral("id")] = m_waitFor;
    QString why;
    const QByteArray bytes = m.encode(&why);
    if (bytes.isEmpty()) fail(QStringLiteral("Wrong input: ") + why);
    else m_proc->write(bytes);
}

void AiWorkerHost::sendLoad()
{
    AiMessage m;
    m_loading = true;
    m_onGpu = useGpu();
    m.header = {{QStringLiteral("cmd"), QStringLiteral("load")}, {QStringLiteral("model"), m_active->key()},
                {QStringLiteral("path"), m_models->filePath(m_active->model, m_active->net.file)},
                {QStringLiteral("library"), m_models->libraryPath(m_active->model, QStringLiteral("cpu"))}};
    if (m_onGpu) {
        m.header[QStringLiteral("plugin")] = m_models->libraryPath(m_active->model, QStringLiteral("gpu"));
        m.header[QStringLiteral("vendors")] = QJsonArray::fromVariantList(m_device.value(QStringLiteral("vendors")).toList());
        m.header[QStringLiteral("deviceId")] = m_device.value(QStringLiteral("deviceId")).toInt();
        m.header[QStringLiteral("gpuName")] = m_device.value(QStringLiteral("name")).toString();
        m.header[QStringLiteral("adapterIndex")] = m_adapterIndex;
        if (!m_active->net.file.isEmpty()) m.header[QStringLiteral("smallMemory")] = true;
    }
    if (m_onGpu && !m_active->net.steps.isEmpty())
        m.header[QStringLiteral("split")] = QJsonObject{{QStringLiteral("steps"), QJsonArray::fromStringList(m_active->net.steps)},
                                                        {QStringLiteral("heads"), m_active->net.heads}, {QStringLiteral("parts"), m_active->net.parts}, {QStringLiteral("rows"), m_active->net.rows}};
    if (const AiEntry *e = m_models->entry(m_active->model); e && !e->fixed.isEmpty()) {
        QJsonObject o;
        for (auto i = e->fixed.begin(); i != e->fixed.end(); ++i) o.insert(i.key(), i.value());
        m.header[QStringLiteral("fixed")] = o;
    }
    if (!m_active->net.inner.isEmpty()) m.header[QStringLiteral("inner")] = QJsonArray::fromStringList(m_active->net.inner);
    send(m);
}

void AiWorkerHost::sendRun()
{
    AiMessage m;
    m_loading = false;
    m.header = {{QStringLiteral("cmd"), QStringLiteral("run")}, {QStringLiteral("model"), m_active->key()},
                {QStringLiteral("outputs"), QJsonArray::fromStringList(m_active->outputs)}};
    if (!m_active->nets.isEmpty()) {
        m.header = m_active->header;
        m.header[QStringLiteral("cmd")] = QStringLiteral("track");
        m.header[QStringLiteral("model")] = m_active->model;
    }
    m.tensors = m_active->inputs;
    send(m);
}

void AiWorkerHost::read()
{
    if (!m_proc) return;
    m_reader.feed(m_proc->readAllStandardOutput());
    AiMessage m;
    while (m_proc && m_reader.next(&m)) answer(m);
    if (m_proc && !m_reader.error().isEmpty()) workerGone(QStringLiteral("sent a broken answer (%1)").arg(m_reader.error()));
}

void AiWorkerHost::answer(const AiMessage &m)
{
    if (!m_active || m.header.value(QLatin1String("id")).toInteger() != m_waitFor) return;
    const QString error = m.header.value(QLatin1String("error")).toString();
    const double ms = m.header.value(QLatin1String("ms")).toDouble();
    if (!error.isEmpty()) {
        if (m.header.value(QLatin1String("forgotten")).toBool()) {
            AiResult r;
            r.error = error;
            r.forgotten = true;
            finish(r);
            return;
        }
        if (!m.header.value(QLatin1String("gpu")).toBool()) { fail(QStringLiteral("The model failed: ") + error); return; }
        // Another GPU came up: a process can use only one, so a new one tries the next number.
        const int count = m.header.value(QLatin1String("adapters")).toInt();
        if (count > 0) {
            m_tried << m.header.value(QLatin1String("adapterIndex")).toInt();
            for (int i = 0; i < count; ++i) {
                if (m_tried.contains(i)) continue;
                endWorker(true);
                m_adapterIndex = i;
                sendLoad();
                return;
            }
        }
        m_adapterIndex = -1;
        gpuFailed(error);
        return;
    }
    if (m_loading) {
        m_loaded.insert(m_active->key(), m.header.value(QLatin1String("adapter")).toString());
        m_active->firstMs += ms;
        if (m_active->test) makeTestInputs(m.header.value(QLatin1String("inputs")).toArray());
        sendNext();
        return;
    }
    if (m_active->test && ++m_active->runs == 1) {      // the first run prepares a lot, the second counts
        m_active->firstMs += ms;
        sendRun();
        return;
    }
    AiResult r;
    r.ok = true;
    r.ms = ms;
    r.outputs = m.tensors;
    r.score = m.header.value(QLatin1String("score")).toDouble();
    finish(r);
}

// Mid grey for a picture ([1, channels, height, width]), zeros for the rest;
// a free dimension is 1.
void AiWorkerHost::makeTestInputs(const QJsonArray &inputs)
{
    m_active->inputs.clear();
    m_active->runs = 0;
    for (const QJsonValue &v : inputs) {
        AiTensor t;
        t.name = v[QLatin1String("name")].toString();
        t.type = v[QLatin1String("type")].toString();
        for (const QJsonValue &d : v[QLatin1String("shape")].toArray()) t.shape << qMax<qint64>(d.toInteger(1), d.toInteger(1) < 0 ? 1 : 0);
        const qint64 bytes = AiMessage::bytesOf(t.type, t.shape);
        t.data = QByteArray(qMax<qint64>(bytes, 0), '\0');
        if (t.shape.size() == 4 && t.type == QLatin1String("f32"))
            for (qint64 i = 0; i + 4 <= t.data.size(); i += 4) qToLittleEndian<float>(0.5f, t.data.data() + i);
        m_active->inputs << t;
    }
}
