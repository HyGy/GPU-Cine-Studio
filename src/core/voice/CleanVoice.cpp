#include "CleanVoice.h"
#include "core/LocalPath.h"
#include "core/ml/AiModels.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDataStream>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QtEndian>
#include <algorithm>

namespace {
constexpr int kBucket = 1000;
constexpr int kVersion = 1;         // of the way the sound is made: another one makes every file again
CleanVoice *s_voice = nullptr;

QString folder(const QString &projectDir) { return projectDir + QStringLiteral("/.cache/clean-voice"); }
bool isVoice(const QJsonValue &e) { return e.toObject().value(QLatin1String("type")).toString() == QLatin1String(CleanVoice::kType); }
}

CleanVoice::CleanVoice(AiModels *models, QObject *parent) : QObject(parent), m_models(models)
{
    s_voice = this;
    // a model that has just arrived: what waits for it goes on
    const auto go = [this] { QMetaObject::invokeMethod(this, [this] { touch(); next(); }, Qt::QueuedConnection); };
    connect(m_models, &AiModels::modelsChanged, this, go);
    connect(m_models, &AiModels::filesChanged, this, go);
}

CleanVoice::~CleanVoice()
{
    shutdown();
    s_voice = nullptr;
}

// ---- the files -----------------------------------------------------------------

QString CleanVoice::key(const QString &file)
{
    static const QRegularExpression odd(QStringLiteral("[^\\w.-]+"), QRegularExpression::UseUnicodePropertiesOption);
    const QFileInfo fi(file);
    if (file.isEmpty() || !fi.isFile()) return {};
    const QByteArray id = QStringLiteral("%1|%2|%3|%4").arg(fi.absoluteFilePath()).arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch()).arg(kVersion).toUtf8();
    return fi.completeBaseName().replace(odd, QStringLiteral("_")).left(60) + QLatin1Char('_')
           + QString::fromLatin1(QCryptographicHash::hash(id, QCryptographicHash::Sha256).toHex().left(16)) + QStringLiteral(".wav");
}

QString CleanVoice::find(const QString &projectDir, const QString &file)
{
    if (projectDir.isEmpty()) return {};
    const QString name = key(file);
    if (name.isEmpty()) return {};
    for (int n = 0; QFileInfo::exists(folder(projectDir) + QStringLiteral("/%1").arg(n)); ++n)
        if (const QString p = folder(projectDir) + QStringLiteral("/%1/").arg(n) + name; QFileInfo::exists(p)) return p;
    return {};
}

QString CleanVoice::why(const QString &file) const { return m_failed.value(plainLocalPath(file)); }

void CleanVoice::open(const QString &projectDir)
{
    if (projectDir == m_dir) return;
    cancelAll();
    m_dir = projectDir;
    m_failed.clear();
    m_waveforms.clear();
    m_drawing.clear();
    touch();
}

// What a stopped run left behind.
void CleanVoice::tidy()
{
    if (m_target.isEmpty()) return;
    const QFileInfo t(m_target);
    const auto rest = QDir(t.path()).entryInfoList({t.fileName() + QStringLiteral(".*")}, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo &f : rest) {
        if (f.isDir()) QDir(f.absoluteFilePath()).removeRecursively();
        else QFile::remove(f.absoluteFilePath());
    }
    m_target.clear();
}

// ---- its waveform ----------------------------------------------------------------

namespace {
// As WaveformGenerator reads it (version 2: the 100 are exact): 100 pairs (lowest, highest) a second of the channels' average.
bool drawWaveform(const QString &sound, const QString &to)
{
    constexpr int kPerSecond = 100, kFrames = 48000 / kPerSecond;
    QFile f(sound);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray head = f.read(44);
    if (head.size() != 44) return false;
    const int channels = qFromLittleEndian<quint16>(head.constData() + 22);
    if (channels < 1 || channels > 2) return false;
    const quint32 count = quint32(((f.size() - 44) / (2 * channels) + kFrames - 1) / kFrames);
    QSaveFile o(to);
    if (!o.open(QIODevice::WriteOnly)) return false;
    QDataStream s(&o);
    s.setByteOrder(QDataStream::LittleEndian);
    s.setFloatingPointPrecision(QDataStream::SinglePrecision);
    s.writeRawData("WFM1", 4);
    s << quint32(2) << count << quint32(kPerSecond);
    QList<qint16> block(kFrames * channels);
    for (quint32 i = 0; i < count; ++i) {
        const qint64 n = f.read(reinterpret_cast<char *>(block.data()), block.size() * 2) / 2;
        float low = 0, high = 0;
        for (qint64 k = 0; k + channels <= n; k += channels) {
            const float v = (channels == 2 ? (block[k] + block[k + 1]) / 2.f : block[k]) / 32768.f;
            low = std::min(low, v);
            high = std::max(high, v);
        }
        s << low << high;
    }
    return s.status() == QDataStream::Ok && o.commit();
}
}

QString CleanVoice::waveform(const QString &path)
{
    const QString file = plainLocalPath(path);
    if (const QString w = m_waveforms.value(file); !w.isEmpty() && QFileInfo::exists(w)) return w;
    const QString sound = find(m_dir, file);
    if (sound.isEmpty()) return {};
    const QString to = sound.chopped(4) + QStringLiteral(".wfm");
    if (QFileInfo::exists(to)) { m_waveforms.insert(file, to); return to; }
    if (m_drawing.contains(to)) return {};
    m_drawing.insert(to);
    QThread *t = QThread::create([sound, to] { drawWaveform(sound, to); });
    connect(t, &QThread::finished, this, [this, t, to] {
        if (QFileInfo::exists(to)) m_drawing.remove(to);
        t->deleteLater();
        touch();
    });
    t->start(QThread::LowPriority);
    return {};
}

// ---- the work ------------------------------------------------------------------

QString CleanVoice::program() const
{
    if (!m_testProgram.isEmpty()) return m_testProgram;
    return m_models->isReady(QLatin1String(kModel)) ? m_models->filePath(QLatin1String(kModel)) : QString();
}

QString CleanVoice::state(const QString &path) const
{
    const QString file = plainLocalPath(path);
    if (file.isEmpty()) return {};
    if (file == m_file) return QStringLiteral("running");
    if (!find(m_dir, file).isEmpty()) return QStringLiteral("ready");
    if (m_failed.contains(file)) return QStringLiteral("failed");
    if (program().isEmpty()) return QStringLiteral("no-model");
    return m_queue.contains(file) ? QStringLiteral("waiting") : QString();
}

void CleanVoice::request(const QString &path)
{
    const QString file = plainLocalPath(path);
    if (file.isEmpty() || file == m_file || m_queue.contains(file) || m_failed.contains(file) || !QFileInfo(file).isFile()
        || !find(m_dir, file).isEmpty()) return;
    m_queue << file;
    touch();
    next();
}

void CleanVoice::setForTests(const QString &program)
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API")) return;
    m_testProgram = program;
    touch();
    next();
}

void CleanVoice::retry(const QString &file)
{
    m_failed.remove(plainLocalPath(file));
    request(file);
}

void CleanVoice::next()
{
    if (m_proc || m_queue.isEmpty() || m_dir.isEmpty() || program().isEmpty()) return;
    const QString file = m_queue.takeFirst();
    const QString name = key(file);
    if (name.isEmpty()) { touch(); next(); return; }
    int n = 0;
    while (QDir(folder(m_dir) + QStringLiteral("/%1").arg(n)).entryList(QDir::Files).size() >= kBucket) ++n;
    const QString to = folder(m_dir) + QStringLiteral("/%1").arg(n);
    m_file = file;
    if (!QDir().mkpath(to)) { end(QStringLiteral("The folder cannot be made: ") + to); return; }
    m_target = to + QLatin1Char('/') + name;
    start({{QStringLiteral("media"), file}, {QStringLiteral("out"), m_target}});
}

void CleanVoice::start(const QJsonObject &request)
{
    QJsonObject rq = request;
    const QString model = program();
    rq[QStringLiteral("program")] = model;
    // (a download is a plain file)
    QFile::setPermissions(model, QFile::permissions(model) | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    m_buffer.clear();
    m_progress = 0;
    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(m_proc, &QProcess::readyReadStandardOutput, this, &CleanVoice::read);
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) end(QStringLiteral("It cannot be started: ") + m_proc->errorString());
    });
    connect(m_proc, &QProcess::finished, this, [this] {
        read();         // the last answer may have come just before
        if (m_proc) end(QStringLiteral("It ended unexpectedly."));
    });
    m_proc->start(QCoreApplication::applicationFilePath(), {QStringLiteral("--voice-worker")});
    m_proc->write(QJsonDocument(rq).toJson(QJsonDocument::Compact) + '\n');
    touch();
}

void CleanVoice::read()
{
    if (!m_proc) return;
    m_buffer += m_proc->readAllStandardOutput();
    for (qsizetype i; m_proc && (i = m_buffer.indexOf('\n')) >= 0;) {
        const QJsonObject o = QJsonDocument::fromJson(m_buffer.left(i)).object();
        m_buffer.remove(0, i + 1);
        if (o.contains(QLatin1String("error"))) end(o.value(QLatin1String("error")).toString());
        else if (o.contains(QLatin1String("done"))) {
            if (!m_testModel.isEmpty())
                m_models->setTest(m_testModel, QStringLiteral("ok"), QStringLiteral("Works on the CPU, %1 s").arg(QString::number(o.value(QLatin1String("ms")).toDouble() / 1000, 'f', 2)));
            end({});
        } else if (o.contains(QLatin1String("progress"))) {
            m_progress = o.value(QLatin1String("progress")).toDouble();
            touch();
        }
    }
}

void CleanVoice::end(const QString &error)
{
    stop();
    tidy();
    const QString file = m_file, model = m_testModel;
    m_file.clear();
    m_testModel.clear();
    m_progress = 0;
    if (!error.isEmpty()) {
        qWarning().noquote() << "CleanVoice:" << (file.isEmpty() ? model : file) << error;
        if (!model.isEmpty()) m_models->setTest(model, QStringLiteral("failed"), error);
        else m_failed.insert(file, error);
    }
    touch();
    if (!file.isEmpty()) {
        if (error.isEmpty()) emit ready(file);
        else emit failed(file, error);
    }
    next();
}

void CleanVoice::stop()
{
    if (!m_proc) return;
    QProcess *p = m_proc;
    m_proc = nullptr;
    p->disconnect(this);
    if (p->state() != QProcess::NotRunning) {
        p->kill();
        p->waitForFinished(2000);       // before its files are taken away
    }
    p->deleteLater();
}

void CleanVoice::cancelAll()
{
    m_queue.clear();
    if (m_testModel.isEmpty()) {
        stop();
        tidy();
        m_file.clear();
        m_progress = 0;
    }
    touch();
}

void CleanVoice::shutdown()
{
    m_queue.clear();
    stop();
    tidy();
    m_file.clear();
    m_testModel.clear();
}

void CleanVoice::test(const QString &modelId)
{
    if (m_proc) return m_models->setTest(modelId, QStringLiteral("failed"), QStringLiteral("A recording is being cleaned, try again after it."));
    if (program().isEmpty()) return m_models->setTest(modelId, QStringLiteral("failed"), QStringLiteral("The model is not downloaded."));
    m_models->setTest(modelId, QStringLiteral("running"), QStringLiteral("Testing..."));
    m_testModel = modelId;
    start({{QStringLiteral("test"), true}});
}

// ---- the clip lists ------------------------------------------------------------

QString CleanVoice::resolved(const QString &effects, const QString &path, const QString &projectDir)
{
    const QString file = plainLocalPath(path);
    QJsonArray list = QJsonDocument::fromJson(effects.toUtf8()).array();
    bool found = false;
    for (qsizetype i = 0; i < list.size(); ++i) {
        if (!isVoice(list[i])) continue;
        QJsonObject e = list[i].toObject(), p = e.value(QLatin1String("params")).toObject();
        const QString sound = find(projectDir, file);
        p.insert(QStringLiteral("location"), sound);
        e.insert(QStringLiteral("params"), p);
        list[i] = e;
        found = true;
        if (sound.isEmpty() && e.value(QLatin1String("enabled")).toBool(true) && s_voice && projectDir == s_voice->m_dir)
            QMetaObject::invokeMethod(s_voice, [file] { if (s_voice) s_voice->request(file); }, Qt::QueuedConnection);
    }
    return found ? QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact)) : effects;
}

QStringList CleanVoice::missing(const QVariantList &clips, const QString &projectDir)
{
    QStringList out;
    for (const QVariant &v : clips) {
        const QVariantMap c = v.toMap();
        out += missing(c.value(QStringLiteral("nestedClips")).toList(), projectDir);
        const QString text = c.value(QStringLiteral("effects")).toString(), file = plainLocalPath(c.value(QStringLiteral("itemPath")).toString());
        if (!text.contains(QLatin1String(kType)) || !c.value(QStringLiteral("hasAudio"), true).toBool()) continue;
        const QJsonArray list = QJsonDocument::fromJson(text.toUtf8()).array();
        for (const QJsonValue &e : list)
            if (isVoice(e) && e.toObject().value(QLatin1String("enabled")).toBool(true) && QFileInfo(file).isFile() && find(projectDir, file).isEmpty()) out << file;
    }
    out.removeDuplicates();
    return out;
}
