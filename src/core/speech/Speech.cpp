#include "Speech.h"
#include "SpeechLines.h"
#include "core/ml/AiModels.h"
#include "core/MediaAvailability.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

namespace {
constexpr int kBucket = 1000;

QString nameKey(const QString &file, qint64 size) { return QFileInfo(file).fileName() + QLatin1Char('|') + QString::number(size); }

QJsonObject readJson(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject();
}

QVariantList toList(const QList<SpeechLine> &lines)
{
    QVariantList out;
    for (const SpeechLine &l : lines)
        out << QVariantMap{{QStringLiteral("s"), l.start}, {QStringLiteral("e"), l.end}, {QStringLiteral("text"), l.text}, {QStringLiteral("edited"), l.edited}};
    return out;
}
}

Speech::Speech(AiModels *models, QObject *parent) : QObject(parent), m_models(models) {}

QString Speech::libraryDir(bool tiny) const
{
    const QString here = QCoreApplication::applicationDirPath();
    QStringList places{qEnvironmentVariable(tiny ? "GCS_TINYASR_DIR" : "GCS_WHISPER_DIR"), here + QStringLiteral("/../lib/gpu-cine-studio/") + (tiny ? QStringLiteral("tinyasr") : QStringLiteral("whisper"))};
#ifdef GCS_WHISPER_DEV_DIR
    places << (tiny ? QStringLiteral(GCS_TINYASR_DEV_DIR) : QStringLiteral(GCS_WHISPER_DEV_DIR));
#endif
    for (const QString &p : places)
        if (!p.isEmpty() && QFileInfo::exists(p + (tiny ? QStringLiteral("/libtinyasr.so") : QStringLiteral("/libwhisper.so.1")))) return QDir(p).absolutePath();
    return {};
}

static bool isTiny(const AiEntry *e) { return e && e->engine == QLatin1String("tinyasr"); }

QString Speech::missing(const QString &modelId) const
{
    const bool tiny = isTiny(m_models->entry(modelId));
    if (!libraryDir(tiny).isEmpty()) return {};
    return tiny ? QStringLiteral("TinyASR is missing from this build: scripts/build-tinyasr.sh makes it.")
                : QStringLiteral("The speech recognition (whisper.cpp) is missing from this build: scripts/build-whisper.sh makes it.");
}

QVariantList Speech::languages() const
{
    // whisper's own list
    static const char *const codes[] = {
        "en", "zh", "de", "es", "ru", "ko", "fr", "ja", "pt", "tr", "pl", "ca", "nl", "ar", "sv", "it", "id", "hi", "fi", "vi",
        "he", "uk", "el", "ms", "cs", "ro", "da", "hu", "ta", "no", "th", "ur", "hr", "bg", "lt", "la", "mi", "ml", "cy", "sk",
        "te", "fa", "lv", "bn", "sr", "az", "sl", "kn", "et", "mk", "br", "eu", "is", "hy", "ne", "mn", "bs", "kk", "sq", "sw",
        "gl", "mr", "pa", "si", "km", "sn", "yo", "so", "af", "oc", "ka", "be", "tg", "sd", "gu", "am", "yi", "lo", "uz", "fo",
        "ht", "ps", "tk", "nn", "mt", "sa", "lb", "my", "bo", "tl", "mg", "as", "tt", "haw", "ln", "ha", "ba", "jw", "su", "yue"};
    static const QHash<QString, QString> names{{QStringLiteral("jw"), QStringLiteral("Javanese")}, {QStringLiteral("ht"), QStringLiteral("Haitian Creole")},
        {QStringLiteral("tl"), QStringLiteral("Tagalog")}, {QStringLiteral("no"), QStringLiteral("Norwegian")}, {QStringLiteral("la"), QStringLiteral("Latin")},
        {QStringLiteral("yue"), QStringLiteral("Cantonese")}, {QStringLiteral("su"), QStringLiteral("Sundanese")}, {QStringLiteral("nn"), QStringLiteral("Norwegian Nynorsk")}};
    const QString own = QLocale::system().name().section(QLatin1Char('_'), 0, 0);
    QVariantList all;
    for (const char *c : codes) {
        const QString code = QLatin1String(c);
        const QString name = names.contains(code) ? names.value(code) : QLocale::languageToString(QLocale(code).language());
        all << QVariantMap{{QStringLiteral("code"), code}, {QStringLiteral("name"), name}};
    }
    // the system's language and English first, the rest by name
    const auto rank = [&own](const QVariant &v) {
        const QString c = v.toMap().value(QStringLiteral("code")).toString();
        return c == own ? 0 : c == QLatin1String("en") ? 1 : 2;
    };
    std::sort(all.begin(), all.end(), [&rank](const QVariant &a, const QVariant &b) {
        return rank(a) != rank(b) ? rank(a) < rank(b)
                                  : a.toMap().value(QStringLiteral("name")).toString() < b.toMap().value(QStringLiteral("name")).toString();
    });
    all.prepend(QVariantMap{{QStringLiteral("code"), QString()}, {QStringLiteral("name"), QStringLiteral("Detect automatically")}});
    return all;
}

// ---- recognition -------------------------------------------------------------

QString Speech::start(const QString &path, const QString &modelId, const QString &lang)
{
    const QString file = plainPath(path);
    if (m_proc) return QStringLiteral("Another recognition is running.");
    if (m_testProgram.isEmpty()) {
        if (const QString no = missing(modelId); !no.isEmpty()) return no;
        if (!m_models->isReady(modelId)) return QStringLiteral("The model is not downloaded (Settings > AI > Models).");
    }
    m_file = file;
    m_model = modelId;
    m_language = lang;
    m_note.clear();
    m_device = m_models->deviceFor(modelId);
    run(!m_device.isEmpty());
    return {};
}

void Speech::test(const QString &modelId)
{
    const auto no = [&](const QString &why) { m_models->setTest(modelId, QStringLiteral("failed"), why); };
    if (m_proc) return no(QStringLiteral("A recognition is running, try again after it."));
    if (const QString lacks = missing(modelId); !lacks.isEmpty()) return no(lacks);
    if (!m_models->isReady(modelId)) return no(QStringLiteral("The model is not downloaded."));
    m_models->setTest(modelId, QStringLiteral("running"), QStringLiteral("Testing..."));
    m_testModel = m_model = modelId;
    m_note.clear();
    m_device = m_models->deviceFor(modelId);
    run(!m_device.isEmpty());
}

void Speech::run(bool gpu)
{
    m_onGpu = gpu;
    m_buffer.clear();
    m_progress = 0;
    m_stage = QStringLiteral("Starting");
    const AiEntry *e = m_models->entry(m_model);
    QJsonObject rq{{QStringLiteral("model"), m_models->filePath(m_model)}, {QStringLiteral("vad"), m_models->filePath(m_model, QStringLiteral("ggml-silero-v6.2.0.bin"))},
                   {QStringLiteral("libs"), libraryDir()}, {QStringLiteral("heads"), e ? e->wordTimes : QString()},
                   {QStringLiteral("language"), e && !e->prompt.isEmpty() ? e->prompt : m_language}};
    if (isTiny(e)) {
        rq = QJsonObject{{QStringLiteral("engine"), e->engine}, {QStringLiteral("model"), m_models->filePath(m_model)},
                         {QStringLiteral("vad"), m_models->filePath(m_model, QStringLiteral("silero_vad.onnx.gz"))}, {QStringLiteral("libs"), libraryDir(true)},
                         {QStringLiteral("language"), m_testModel.isEmpty() ? m_language : e->language.section(QLatin1Char(','), 0, 0)}};
    } else if (e && !e->family.isEmpty()) {
        rq[QStringLiteral("vocabulary")] = m_models->filePath(m_model, QStringLiteral("vocab.json"));
        rq[QStringLiteral("narrow")] = m_models->narrow();
    }
    if (m_testModel.isEmpty()) rq[QStringLiteral("media")] = m_file;
    else rq[QStringLiteral("test")] = true;
    if (gpu)
        rq[QStringLiteral("gpu")] = QJsonObject{{QStringLiteral("vendors"), QJsonArray::fromVariantList(m_device.value(QStringLiteral("vendors")).toList())},
                                                {QStringLiteral("deviceId"), m_device.value(QStringLiteral("deviceId")).toInt()},
                                                {QStringLiteral("gpuName"), m_device.value(QStringLiteral("name")).toString()}};
    m_proc = new QProcess(this);
    m_proc->setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(m_proc, &QProcess::readyReadStandardOutput, this, &Speech::read);
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) gone(QStringLiteral("The recognition cannot be started: ") + m_proc->errorString(), false);
    });
    connect(m_proc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        read();         // the last answer may have come just before
        if (m_proc) gone(status == QProcess::CrashExit ? QStringLiteral("The recognition stopped unexpectedly (signal %1).").arg(code)
                                                       : QStringLiteral("The recognition ended unexpectedly (code %1).").arg(code), m_onGpu);
    });
    if (m_testProgram.isEmpty()) m_proc->start(QCoreApplication::applicationFilePath(), {QStringLiteral("--speech-worker")});
    else m_proc->start(m_testProgram, {});
    m_proc->write(QJsonDocument(rq).toJson(QJsonDocument::Compact) + '\n');
    emit changed();
}

void Speech::read()
{
    if (!m_proc) return;
    m_buffer += m_proc->readAllStandardOutput();
    for (qsizetype i; m_proc && (i = m_buffer.indexOf('\n')) >= 0;) {
        const QJsonObject o = QJsonDocument::fromJson(m_buffer.left(i)).object();
        m_buffer.remove(0, i + 1);
        answer(o);
    }
}

void Speech::answer(const QJsonObject &o)
{
    const auto str = [&o](const char *k) { return o.value(QLatin1String(k)).toString(); };
    if (o.contains(QLatin1String("error"))) {
        gone(str("error"), o.value(QLatin1String("gpu")).toBool());
    } else if (o.contains(QLatin1String("done"))) {
        const QString model = m_testModel, note = m_note;
        if (!model.isEmpty()) {
            stop();
            end();
            m_models->setTest(model, QStringLiteral("ok"), QStringLiteral("Works on %1, %2 s%3")
                .arg(str("device") == QLatin1String("CPU") ? QStringLiteral("the CPU") : str("device"),
                     QString::number(o.value(QLatin1String("ms")).toDouble() / 1000, 'f', 2), note.isEmpty() ? QString() : QStringLiteral(". ") + note));
            return;
        }
        const QString file = m_file;
        stop();
        end();
        emit finished(file, true, note);
    } else if (o.contains(QLatin1String("bits"))) {
        if (m_testModel.isEmpty()) emit bits(m_file, o.value(QLatin1String("bits")).toInt());
    } else if (o.contains(QLatin1String("note"))) {
        m_note = m_note.isEmpty() ? str("note") : m_note + QLatin1Char(' ') + str("note");
    } else if (o.contains(QLatin1String("lines"))) {
        QList<SpeechLine> l;
        for (const QJsonValue &v : o.value(QLatin1String("lines")).toArray())
            l << SpeechLine{v[QLatin1String("s")].toDouble(), v[QLatin1String("e")].toDouble(), v[QLatin1String("text")].toString(), false};
        emit lines(m_file, toList(l));
    } else if (o.contains(QLatin1String("language"))) {
        emit language(m_file, str("language"));
    } else if (o.contains(QLatin1String("progress"))) {
        m_progress = o.value(QLatin1String("progress")).toDouble();
        emit changed();
    } else if (o.contains(QLatin1String("stage"))) {
        const QString s = str("stage");
        m_stage = s == QLatin1String("sound") ? QStringLiteral("Reading the sound") : s == QLatin1String("model") ? QStringLiteral("Loading the model")
                                                                                    : QStringLiteral("Transcribing");
        emit changed();
    }
}

void Speech::gone(const QString &how, bool gpu)
{
    qWarning().noquote() << "Speech:" << how;
    stop();
    if (gpu && m_onGpu) {
        m_note = QStringLiteral("Ran on the CPU: ") + how;
        if (m_testModel.isEmpty()) emit restarted(m_file);
        run(false);
        return;
    }
    const QString model = m_testModel, file = m_file;
    end();
    if (!model.isEmpty()) m_models->setTest(model, QStringLiteral("failed"), how);
    else emit finished(file, false, how);
}

void Speech::end()
{
    m_file.clear();
    m_testModel.clear();
    m_stage.clear();
    m_progress = 0;
    emit changed();
}

void Speech::stop()
{
    if (!m_proc) return;
    QProcess *p = m_proc;
    m_proc = nullptr;
    p->disconnect(this);
    if (p->state() == QProcess::NotRunning) { p->deleteLater(); return; }
    connect(p, &QProcess::finished, p, &QObject::deleteLater);
    connect(p, &QProcess::errorOccurred, p, [p](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) p->deleteLater(); });
    p->kill();
}

void Speech::cancel()
{
    if (m_file.isEmpty()) return;
    const QString file = m_file;
    stop();
    end();
    emit finished(file, true, QStringLiteral("Stopped before the end."));
}

void Speech::shutdown()
{
    stop();
    m_file.clear();
    m_testModel.clear();
}

// ---- the files -----------------------------------------------------------------

void Speech::open(const QString &projectDir)
{
    if (!m_file.isEmpty()) { stop(); end(); }
    m_dir = projectDir;
    m_scanned = false;
    m_byPath.clear();
    m_byName.clear();
}

void Speech::scan()
{
    if (m_scanned || m_dir.isEmpty()) return;
    m_scanned = true;
    QDirIterator it(m_dir + QStringLiteral("/transcripts"), {QStringLiteral("*.json")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        const QJsonObject o = readJson(p);
        const QString file = o.value(QLatin1String("file")).toString();
        if (file.isEmpty()) continue;
        m_byPath.insert(file, p);
        m_byName.insert(nameKey(file, o.value(QLatin1String("size")).toInteger()), p);
    }
}

QString Speech::pathFor(const QString &file) const
{
    static const QRegularExpression odd(QStringLiteral("[^\\w.-]+"), QRegularExpression::UseUnicodePropertiesOption);
    const QString name = QFileInfo(file).completeBaseName().replace(odd, QStringLiteral("_")).left(60) + QLatin1Char('_')
        + QString::fromLatin1(QCryptographicHash::hash(file.toUtf8(), QCryptographicHash::Sha1).toHex().left(10)) + QStringLiteral(".json");
    int n = 0;
    const auto dir = [this](int i) { return m_dir + QStringLiteral("/transcripts/%1").arg(i, 3, 10, QLatin1Char('0')); };
    while (QDir(dir(n)).entryList(QDir::Files).size() >= kBucket) ++n;
    return dir(n) + QLatin1Char('/') + name;
}

// (a file imported just now is a file:// URL until the project is saved)
QString Speech::plainPath(const QString &path) const { return MediaPaths::toLocalPath(path); }

bool Speech::has(const QString &path)
{
    const QString file = plainPath(path);
    scan();
    return m_byPath.contains(file) || (!m_byName.isEmpty() && m_byName.contains(nameKey(file, QFileInfo(file).size())));
}

QStringList Speech::files()
{
    scan();
    return m_byPath.keys();
}

QVariantMap Speech::usage()
{
    scan();
    QVariantList kids;
    double all = 0;
    QStringList names = m_byPath.keys();
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return QFileInfo(a).fileName().compare(QFileInfo(b).fileName(), Qt::CaseInsensitive) < 0; });
    for (const QString &f : std::as_const(names)) {
        const double bytes = double(QFileInfo(m_byPath.value(f)).size());
        all += bytes;
        kids << QVariantMap{{QStringLiteral("key"), f}, {QStringLiteral("label"), QFileInfo(f).fileName()}, {QStringLiteral("detail"), QString()},
                            {QStringLiteral("bytes"), bytes}, {QStringLiteral("files"), 1.0}, {QStringLiteral("busy"), f == m_file}};
    }
    return {{QStringLiteral("kind"), QStringLiteral("transcripts")}, {QStringLiteral("label"), QStringLiteral("Transcripts")}, {QStringLiteral("path"), m_dir + QStringLiteral("/transcripts")}, {QStringLiteral("bytes"), all},
            {QStringLiteral("files"), double(names.size())}, {QStringLiteral("deletable"), true}, {QStringLiteral("busy"), !m_file.isEmpty()}, {QStringLiteral("children"), kids}};
}

QVariantMap Speech::load(const QString &path)
{
    const QString file = plainPath(path);
    scan();
    QString p = m_byPath.value(file);
    if (p.isEmpty()) p = m_byName.value(nameKey(file, QFileInfo(file).size()));
    if (p.isEmpty()) return {};
    const QJsonObject o = readJson(p);
    // (made by a newer version: not ours to change)
    if (o.value(QLatin1String("version")).toInt() != 1 || !o.value(QLatin1String("lines")).isArray()) return {};
    return o.toVariantMap();
}

bool Speech::save(const QString &path, const QVariantMap &text)
{
    const QString file = plainPath(path);
    if (m_dir.isEmpty() || file.isEmpty()) return false;
    scan();
    const qint64 size = QFileInfo(file).size();
    QString p = m_byPath.value(file);
    if (text.isEmpty()) {
        if (p.isEmpty()) p = m_byName.value(nameKey(file, size));
        m_byPath.remove(file);
        m_byName.remove(nameKey(file, size));
        return p.isEmpty() || QFile::remove(p) || !QFileInfo::exists(p);
    }
    if (p.isEmpty()) p = pathFor(file);
    QJsonObject o = QJsonObject::fromVariantMap(text);
    o[QStringLiteral("version")] = 1;
    o[QStringLiteral("file")] = file;
    o[QStringLiteral("size")] = size;
    QDir().mkpath(QFileInfo(p).path());
    QSaveFile f(p);
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Indented);
    if (!f.open(QIODevice::WriteOnly) || f.write(b) != b.size() || !f.commit()) {
        qWarning().noquote() << "Speech: cannot write" << p << f.errorString();
        return false;
    }
    m_byPath.insert(file, p);
    m_byName.insert(nameKey(file, size), p);
    return true;
}

bool Speech::copyTo(const QString &newProjectDir)
{
    bool ok = true;
    if (newProjectDir != m_dir) {
        const QDir from(m_dir);
        QDirIterator it(m_dir + QStringLiteral("/transcripts"), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next(), to = newProjectDir + QLatin1Char('/') + from.relativeFilePath(file);
            if (QFile::exists(to)) continue;
            if (!QDir().mkpath(QFileInfo(to).path()) || !QFile::copy(file, to)) ok = false;
        }
        m_dir = newProjectDir;
        m_scanned = false;
        m_byPath.clear();
        m_byName.clear();
    }
    return ok;
}

QVariantMap Speech::readSubtitles(const QString &path, bool keepRows) const
{
    const auto no = [](const QString &why) { return QVariantMap{{QStringLiteral("ok"), false}, {QStringLiteral("message"), why}}; };
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return no(QStringLiteral("The file cannot be read: ") + f.errorString());
    if (f.size() > 50 * 1024 * 1024) return no(QStringLiteral("This is not a subtitle file."));
    QString error;
    const QList<SpeechLine> l = SpeechLines::parse(f.readAll(), &error, keepRows);
    if (l.isEmpty()) return no(error);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("lines"), toList(l)}};
}

QString Speech::writeSubtitles(const QString &path, const QVariantList &lines) const
{
    QList<SpeechLine> l;
    for (const QVariant &v : lines) {
        const QVariantMap m = v.toMap();
        l << SpeechLine{m.value(QStringLiteral("s")).toDouble(), m.value(QStringLiteral("e")).toDouble(), m.value(QStringLiteral("text")).toString(), false};
    }
    QSaveFile f(path);
    const QByteArray b = SpeechLines::toSrt(l);
    return f.open(QIODevice::WriteOnly) && f.write(b) == b.size() && f.commit() ? QString() : QStringLiteral("The file cannot be written: ") + f.errorString();
}
