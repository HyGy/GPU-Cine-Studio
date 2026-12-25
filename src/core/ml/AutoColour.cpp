#include "AutoColour.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QJSEngine>
#include <QThreadPool>
#include <QtQml>
#include <memory>

#include "../ColourMatte.h"
#include "../LutLibrary.h"
#include "AiModels.h"
#include "AiWorkerHost.h"

using namespace AutoLutMath;

namespace {
struct Method { const char *id, *name; QStringList models; };
const QList<Method> &all()
{
    // AutoLUT: both sizes together are the best when both are there
    static const QList<Method> m{{"autolut", "AutoLUT", {QStringLiteral("autolut-v4-base"), QStringLiteral("autolut-v4-small")}},
                                 {"deeplpf", "DeepLPF", {QStringLiteral("deeplpf")}}};
    return m;
}
} // namespace

struct AutoColour::Job {
    QString method, name, credit, clipName, note;
    QStringList models;             // still to run
    QImage picture;
    QList<AiTensor> inputs;
    Lut3 lut;
    QJSValue done;
    QElapsedTimer clock;
    QString times;
};

AutoColour::AutoColour(AiModels *models, AiWorkerHost *worker, ColourMatte *matte, LutLibrary *luts, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_matte(matte), m_luts(luts)
{
    connect(models, &AiModels::modelsChanged, this, &AutoColour::methodsChanged);
    connect(models, &AiModels::filesChanged, this, &AutoColour::methodsChanged);
}

QVariantList AutoColour::methods() const
{
    QVariantList out;
    for (const Method &m : all()) {
        QString first, credit;
        bool ready = false;
        for (const QVariant &v : m_models->models()) {
            auto *item = qvariant_cast<QObject *>(v);
            const QString id = item ? item->property("modelId").toString() : QString();
            if (!m.models.contains(id)) continue;
            if (first.isEmpty()) {
                first = id;
                credit = item->property("info").toMap().value(QStringLiteral("attribution")).toString();
            }
            ready = ready || m_models->isReady(id);
        }
        if (first.isEmpty()) continue;
        out << QVariantMap{{QStringLiteral("id"), QString::fromLatin1(m.id)}, {QStringLiteral("name"), QString::fromLatin1(m.name)},
                           {QStringLiteral("credit"), credit}, {QStringLiteral("model"), first}, {QStringLiteral("ready"), ready}};
    }
    return out;
}

void AutoColour::run(const QString &method, const QString &clipName, const QJSValue &done)
{
    auto job = std::make_shared<Job>();
    job->done = done;
    if (m_busy) { finish(job, {{QStringLiteral("message"), QStringLiteral("Wait until the last one is ready.")}}); return; }
    for (const Method &m : all()) {
        if (method != QLatin1String(m.id)) continue;
        job->method = method;
        job->name = QString::fromLatin1(m.name);
        for (const QString &id : m.models) if (m_models->isReady(id)) job->models << id;
    }
    for (const QVariant &v : methods())
        if (v.toMap().value(QStringLiteral("id")) == method) job->credit = v.toMap().value(QStringLiteral("credit")).toString();
    job->clipName = clipName;
    job->picture = m_matte->inputPicture();
    if (job->models.isEmpty()) { finish(job, {{QStringLiteral("message"), QStringLiteral("The AI model is not downloaded.")}}); return; }
    if (job->picture.isNull()) { finish(job, {{QStringLiteral("message"), QStringLiteral("There is no picture of this node yet.")}}); return; }
    m_busy = true;
    job->clock.start();
    emit busyChanged();

    auto *w = new QFutureWatcher<void>(this);
    connect(w, &QFutureWatcher<void>::finished, this, [this, w, job] { w->deleteLater(); next(job); });
    QPromise<void> promise;
    w->setFuture(promise.future());
    QThreadPool::globalInstance()->start([job, p = std::make_shared<QPromise<void>>(std::move(promise))] {
        p->start();
        job->inputs = job->method == QLatin1String("deeplpf") ? deepLpfInputs(job->picture) : autoLutInputs(job->picture);
        p->finish();
    });
}

void AutoColour::next(const std::shared_ptr<Job> &job)
{
    if (job->models.isEmpty()) {
        QVariantMap r = m_luts->add(job->lut, job->clipName, job->name, job->credit, job->picture);
        r.insert(QStringLiteral("note"), job->note);
        qInfo().noquote() << "AutoColour:" << job->name + QLatin1Char(':') + job->times << "LUT" << job->clock.elapsed() << "ms";
        finish(job, r);
        return;
    }
    const QString model = job->models.takeFirst();
    m_worker->submit(model, job->inputs, this, [this, job, model](const AiResult &r) {
        job->times += QStringLiteral(" %1 %2 ms (the run %3 ms on %4),").arg(model).arg(job->clock.elapsed()).arg(r.ms, 0, 'f', 0).arg(r.device);
        if (!r.ok) { finish(job, {{QStringLiteral("message"), r.error}}); return; }
        if (!r.note.isEmpty()) job->note = r.note;
        auto *w = new QFutureWatcher<Lut3>(this);
        connect(w, &QFutureWatcher<Lut3>::finished, this, [this, w, job] {
            w->deleteLater();
            const Lut3 lut = w->result();
            if (lut.isNull()) { finish(job, {{QStringLiteral("message"), QStringLiteral("The model's answer cannot be used.")}}); return; }
            job->lut = job->lut.isNull() ? lut : mean(job->lut, lut);
            next(job);
        });
        auto p = std::make_shared<QPromise<Lut3>>();
        w->setFuture(p->future());
        QThreadPool::globalInstance()->start([job, p, outputs = r.outputs] {
            p->start();
            p->addResult(job->method == QLatin1String("deeplpf") ? (outputs.isEmpty() ? Lut3() : fit(job->inputs.first(), outputs.first()))
                                                                 : autoLutResult(outputs));
            p->finish();
        });
    });
}

void AutoColour::finish(const std::shared_ptr<Job> &job, QVariantMap result)
{
    if (!result.contains(QStringLiteral("ok"))) result.insert(QStringLiteral("ok"), false);
    if (!job->method.isEmpty() && m_busy && !job->picture.isNull()) { m_busy = false; emit busyChanged(); }
    QJSEngine *js = qjsEngine(this);
    if (js && job->done.isCallable()) {
        const QJSValue answer = job->done.call({js->toScriptValue(result)});
        if (answer.isError()) qWarning() << "AutoColour:" << answer.toString();
    }
}
