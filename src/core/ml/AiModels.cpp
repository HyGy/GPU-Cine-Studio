#include "AiModels.h"
#include "core/AppPaths.h"

#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSettings>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QSaveFile>
#include <QThread>
#include <QUrl>

QString AiModelItem::progressText() const
{
    QString s = QStringLiteral("%1 of %2").arg(AiStore::sizeText(m_done), AiStore::sizeText(m_total));
    if (m_speed > 0) s += QStringLiteral(", %1/s").arg(AiStore::sizeText(qint64(m_speed)));
    return s;
}

AiModels::AiModels(QObject *parent) : QObject(parent)
{
    QFile f(QStringLiteral(":/ml/models.json"));
    QString error;
    QByteArray json = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    QFile languages(QStringLiteral(":/ml/buzzasr.json"));      // (made by scripts/make-buzzasr-list.py)
    if (languages.open(QIODevice::ReadOnly)) {
        QJsonObject all = QJsonDocument::fromJson(json).object();
        QJsonArray models = all.value(QLatin1String("models")).toArray();
        for (const QJsonValue &m : QJsonDocument::fromJson(languages.readAll()).object().value(QLatin1String("models")).toArray()) models.append(m);
        all[QStringLiteral("models")] = models;
        json = QJsonDocument(all).toJson(QJsonDocument::Compact);
    }
    load(json, false, &error);
    if (!error.isEmpty()) qWarning().noquote() << "AiModels: the built-in list is broken:" << error;
}

AiModels::~AiModels()
{
    for (AiModelItem *it : std::as_const(m_items)) if (it->m_check) it->m_check->store(true);
}

void AiModels::load(const QByteArray &json, bool localHttp, QString *error)
{
    m_download.reset();
    m_queue.clear();
    m_list = AiCatalogue::parse(json, localHttp, error);
    const QList<AiModelItem *> old = m_items;
    m_items.clear();
    for (const AiEntry &e : std::as_const(m_list.models)) {
        auto *it = new AiModelItem(this);
        it->m_entry = e;
        QVariantList files;
        for (const AiFile &f : e.files)
            files << QVariantMap{{QStringLiteral("name"), f.name}, {QStringLiteral("size"), AiStore::sizeText(f.size)}};
        it->m_info = {
            {QStringLiteral("name"), e.name}, {QStringLiteral("summary"), e.summary},
            {QStringLiteral("purpose"), e.task == QLatin1String("auto-balance")
                 ? QStringLiteral("Automatic colour balance (Colour tab)")
                 : e.task == QLatin1String("speech") ? QStringLiteral("Transcripts of clips (Clip Monitor)")
                 : e.task == QLatin1String("object-mask") ? QStringLiteral("Object Mask (Colour tab)") : e.task},
            {QStringLiteral("family"), e.family}, {QStringLiteral("language"), e.language}, {QStringLiteral("languageName"), e.languageName},
            {QStringLiteral("errors"), e.errors}, {QStringLiteral("errorsPlain"), e.errorsPlain},
            {QStringLiteral("task"), e.task}, {QStringLiteral("engine"), e.engine},
            {QStringLiteral("version"), e.version}, {QStringLiteral("author"), e.author},
            {QStringLiteral("homepage"), e.homepage}, {QStringLiteral("licence"), e.licenceName},
            {QStringLiteral("licenceUrl"), e.licenceUrl}, {QStringLiteral("attribution"), e.attribution},
            {QStringLiteral("trainingData"), e.trainingData}, {QStringLiteral("files"), files},
            {QStringLiteral("size"), AiStore::sizeText(e.downloadSize())}, {QStringLiteral("devices"), e.devices},
            {QStringLiteral("folder"), AiStore::folder(e, false)}};
        readDevice(it);
        m_items << it;
    }
    scanAll();
    emit modelsChanged();
    for (AiModelItem *it : old) {
        if (it->m_check) it->m_check->store(true);
        it->deleteLater();
    }
}

QString AiModels::setForTests(const QString &catalogue)
{
    if (qEnvironmentVariableIsEmpty("GCS_TEST_API")) return QStringLiteral("only for tests");
    QString error;
    m_builtIn = false;
    load(catalogue.toUtf8(), true, &error);
    return error;
}

QVariantList AiModels::models() const
{
    QVariantList l;
    for (AiModelItem *it : m_items) l << QVariant::fromValue<QObject *>(it);
    return l;
}

QString AiModels::folder() const { return AppPaths::dataDir(); }

AiModelItem *AiModels::find(const QString &id) const
{
    for (AiModelItem *it : m_items) if (it->modelId() == id) return it;
    return nullptr;
}

QList<AiDownload::Part> AiModels::partsOf(const AiEntry &e) const
{
    // The model first: a runtime is then never left without a model that
    // could be deleted together with it.
    QList<AiDownload::Part> parts{{e, false, AiStore::folder(e, false)}};
    for (const QString &r : e.runtimes)
        if (const AiEntry *rt = m_list.runtime(r)) parts << AiDownload::Part{*rt, true, AiStore::folder(*rt, true)};
    return parts;
}

// The state from what is on the disk; a running download or check has its own.
void AiModels::scan(AiModelItem *it)
{
    using S = AiStore::Installed;
    bool ready = true, damaged = false;
    it->m_toDownload.clear();
    it->m_downloadBytes = 0;
    const auto parts = partsOf(it->m_entry);
    for (const AiDownload::Part &p : parts) {
        const S::State s = AiStore::read(p.entry, p.folder).state;
        ready = ready && s == S::Ready;
        damaged = damaged || s == S::Damaged;
        if (s == S::Ready) continue;
        qint64 bytes = p.entry.downloadSize();
        if (s == S::Absent)
            for (const AiFile &f : p.entry.files) {
                const QString whole = p.folder + QLatin1Char('/') + f.name;
                bytes -= qMin(f.size, QFileInfo::exists(whole) ? QFileInfo(whole).size() : QFileInfo(whole + QStringLiteral(".part")).size());
            }
        it->m_downloadBytes += bytes;
        it->m_toDownload << QVariantMap{
            {QStringLiteral("name"), p.entry.name + QLatin1Char(' ') + p.entry.version},
            {QStringLiteral("size"), AiStore::sizeText(bytes)},
            {QStringLiteral("host"), QUrl(p.entry.files.first().url).host()},
            {QStringLiteral("licence"), p.entry.licenceName}, {QStringLiteral("licenceUrl"), p.entry.licenceUrl}};
    }
    it->m_partial = !ready && AiStore::bytesIn(parts.first().folder) > 0;
    if (!it->m_check && !m_queue.contains(it->modelId()))
        it->m_state = ready ? QStringLiteral("ready") : damaged ? QStringLiteral("damaged")
                    : it->m_failed ? QStringLiteral("failed") : QStringLiteral("absent");
    if (!ready) { it->m_testState.clear(); it->m_testText.clear(); }
    emit it->changed();
}

void AiModels::scanAll()
{
    for (AiModelItem *it : std::as_const(m_items)) scan(it);
    const qint64 used = AiStore::bytesIn(AiStore::modelsDir()) + AiStore::bytesIn(AiStore::runtimesDir());
    if (used != m_used) { m_used = used; emit usedChanged(); }
}

void AiModels::refresh() { scanAll(); }

bool AiModels::isReady(const QString &id) const
{
    const AiEntry *e = m_list.model(id);
    if (!e) return false;
    for (const AiDownload::Part &p : partsOf(*e))
        if (AiStore::read(p.entry, p.folder).state != AiStore::Installed::Ready) return false;
    return true;
}

QString AiModels::filePath(const QString &id, const QString &name) const
{
    const AiEntry *e = m_list.model(id);
    if (!e || !isReady(id)) return {};
    if (name.isEmpty() && !e->graph.isEmpty()) {
        QFile ours(QStringLiteral(":/ml/") + e->graph), there(AiStore::folder(*e, false) + QLatin1Char('/') + e->graph);
        if (!ours.open(QIODevice::ReadOnly)) return {};
        const QByteArray want = ours.readAll();
        if (there.open(QIODevice::ReadOnly) && there.readAll() == want) return there.fileName();
        QSaveFile f(there.fileName());      // the first time, or another version of the program made it
        return f.open(QIODevice::WriteOnly) && f.write(want) == want.size() && f.commit() ? there.fileName() : QString();
    }
    for (const AiFile &f : e->files)
        if (name.isEmpty() || f.name == name) return AiStore::folder(*e, false) + QLatin1Char('/') + f.name;
    return {};
}

QString AiModels::libraryPath(const QString &id, const QString &device) const
{
    const AiEntry *e = m_list.model(id);
    if (!e) return {};
    for (const AiDownload::Part &p : partsOf(*e))
        if (p.isRuntime && p.entry.devices.contains(device)) return p.folder + QLatin1Char('/') + p.entry.library;
    return {};
}

void AiModels::setTest(const QString &id, const QString &state, const QString &text)
{
    AiModelItem *it = find(id);
    if (!it) return;
    it->m_testState = state;
    it->m_testText = text;
    emit it->changed();
}

// ---- where they run ---------------------------------------------------------

namespace {
const QString kDeviceForAll = QStringLiteral("ai/deviceForAll"), kDevices = QStringLiteral("ai/device");
}

QString AiModels::deviceKey(const AiEntry &e) { return kDevices + QLatin1Char('/') + (e.family.isEmpty() ? e.id : e.family); }

void AiModels::readDevice(AiModelItem *it)
{
    const QSettings s;
    it->m_device = s.value(deviceKey(it->m_entry), s.value(kDeviceForAll, QStringLiteral("gpu"))).toString();
}

QVariantList AiModels::devices() const
{
    const auto one = [](const QString &id, const QString &name) { return QVariantMap{{QStringLiteral("id"), id}, {QStringLiteral("name"), name}}; };
    QVariantList l{one(QStringLiteral("gpu"), QStringLiteral("As in the top bar (%1)").arg(m_top.isEmpty() ? QStringLiteral("CPU") : m_top.value(QStringLiteral("name")).toString()))};
    for (const QVariant &g : m_gpus) l << one(g.toMap().value(QStringLiteral("id")).toString(), g.toMap().value(QStringLiteral("name")).toString());
    return l << one(QStringLiteral("cpu"), QStringLiteral("CPU"));
}

void AiModels::setDevice(const QString &id, const QString &device)
{
    AiModelItem *it = find(id);
    if (!it || it->m_device == device) return;
    QSettings().setValue(deviceKey(it->m_entry), device);
    for (AiModelItem *o : std::as_const(m_items))
        if (deviceKey(o->m_entry) == deviceKey(it->m_entry)) { readDevice(o); emit o->changed(); }
    emit devicesChanged();
}

void AiModels::setDeviceForAll(const QString &device)
{
    QSettings s;
    s.remove(kDevices);
    s.setValue(kDeviceForAll, device);
    s.sync();
    for (AiModelItem *it : std::as_const(m_items)) { readDevice(it); emit it->changed(); }
    emit devicesChanged();
}

bool AiModels::narrow() const { return QSettings().value(QStringLiteral("ai/narrow"), false).toBool(); }

void AiModels::setNarrow(bool on)
{
    if (on == narrow()) return;
    QSettings().setValue(QStringLiteral("ai/narrow"), on);
    emit devicesChanged();
}

void AiModels::setGpus(const QVariantMap &top, const QVariantList &all)
{
    if (top == m_top && all == m_gpus) return;
    m_top = top;
    m_gpus = all;
    emit devicesChanged();
}

QVariantMap AiModels::deviceFor(const QString &id) const
{
    const AiModelItem *it = find(id);
    if (!it || cpuMode() || it->m_device == QLatin1String("cpu")) return {};
    for (const QVariant &g : m_gpus)
        if (g.toMap().value(QStringLiteral("id")).toString() == it->m_device) return g.toMap();
    return m_top;           // also when the chosen one is no longer in the computer
}

// ---- download --------------------------------------------------------------

void AiModels::download(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check || isReady(id)) return;
    it->m_error.clear();
    it->m_note.clear();
    it->m_failed = false;
    it->m_testState.clear();
    it->m_testText.clear();
    if (m_builtIn && !qEnvironmentVariableIsEmpty("GCS_TEST_API")
        && qEnvironmentVariableIntValue("GCS_AI_REAL_DOWNLOADS") != 1) {
        it->m_error = QStringLiteral("A test run downloads nothing from the internet.");
        it->m_failed = true;
        scan(it);
        return;
    }
    m_queue << id;
    it->m_state = QStringLiteral("downloading");
    it->m_waiting = m_queue.size() > 1;
    it->m_done = it->m_total = 0;
    it->m_speed = 0;
    emit it->changed();
    if (!m_download) startNext();
}

void AiModels::startNext()
{
    if (m_queue.isEmpty()) return;
    const QString id = m_queue.first();
    AiModelItem *it = find(id);
    it->m_waiting = false;
    m_download = std::make_unique<AiDownload>(partsOf(it->m_entry), &m_net);
    AiDownload *d = m_download.get();
    connect(d, &AiDownload::progress, this, [this, it]() { updateFrom(it); });
    connect(d, &AiDownload::finished, this, [this, it, id](const QString &error) {
        m_download.release()->deleteLater();        // we are called from it
        m_queue.removeFirst();
        it->m_error = error;
        it->m_failed = !error.isEmpty();
        scanAll();
        emit filesChanged(id);
        startNext();
    });
    d->start();
}

void AiModels::updateFrom(AiModelItem *it)
{
    if (!m_download) return;
    it->m_state = m_download->checking() ? QStringLiteral("checking") : QStringLiteral("downloading");
    it->m_done = m_download->done();
    it->m_total = m_download->total();
    it->m_speed = m_download->speed();
    emit it->changed();
}

void AiModels::cancel(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it) return;
    if (it->m_check) { it->m_check->store(true); return; }
    const qsizetype at = m_queue.indexOf(id);
    if (at < 0) return;
    if (at == 0) {
        m_download->cancel();
        m_download.reset();
    }
    m_queue.removeAt(at);
    it->m_waiting = false;
    scanAll();
    if (at == 0) startNext();
}

// ---- delete, check ---------------------------------------------------------

void AiModels::remove(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check) return;
    it->m_error.clear();
    it->m_note.clear();
    it->m_failed = false;
    QStringList kept, gone;
    const auto parts = partsOf(it->m_entry);
    QDir().mkpath(AiStore::lockDir());
    for (const AiDownload::Part &p : parts) {
        QString user;       // another model that needs this runtime
        if (p.isRuntime)
            for (const AiModelItem *o : std::as_const(m_items))
                if (o != it && o->m_entry.runtimes.contains(p.entry.id)
                    && (m_queue.contains(o->modelId())
                        || AiStore::read(o->m_entry, AiStore::folder(o->m_entry, false)).state != AiStore::Installed::Absent))
                    user = o->m_entry.name;
        if (!user.isEmpty()) { kept << p.entry.name; continue; }
        QLockFile lock(AiStore::lockDir() + QLatin1Char('/') + p.entry.id + QStringLiteral(".lock"));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) {
            if (p.isRuntime) { kept << p.entry.name; continue; }
            it->m_error = QStringLiteral("%1 is being downloaded in another window of the program.").arg(p.entry.name);
            scanAll();
            return;
        }
        const bool was = QFileInfo::exists(p.folder);
        AiStore::removeFolder(p.folder);
        if (p.isRuntime && was) gone << p.entry.name;
    }
    it->m_note = QStringLiteral("Deleted.");
    if (!gone.isEmpty()) it->m_note += QStringLiteral(" Also deleted, no other model needs it: %1.").arg(gone.join(QStringLiteral(", ")));
    if (!kept.isEmpty()) it->m_note += QStringLiteral(" Kept, another model needs it: %1.").arg(kept.join(QStringLiteral(", ")));
    scanAll();
    emit filesChanged(id);
}

void AiModels::check(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check) return;
    auto stop = std::make_shared<std::atomic_bool>(false);
    auto bad = std::make_shared<QStringList>();
    it->m_check = stop;
    it->m_state = QStringLiteral("checking");
    it->m_error.clear();
    it->m_note.clear();
    it->m_done = it->m_total = 0;
    emit it->changed();
    QThread *t = QThread::create([parts = partsOf(it->m_entry), stop, bad]() {
        for (const AiDownload::Part &p : parts) {
            AiStore::Installed there = AiStore::read(p.entry, p.folder);
            if (there.state == AiStore::Installed::Absent) continue;
            QStringList damaged;
            for (const AiFile &f : std::as_const(there.files)) {
                QFile file(p.folder + QLatin1Char('/') + f.name);
                QString want = f.sha256;
                for (const AiFile &c : p.entry.files) if (c.name == f.name) want = c.sha256;
                QCryptographicHash hash(QCryptographicHash::Sha256);
                if (file.open(QIODevice::ReadOnly)) {
                    QByteArray buf(1024 * 1024, Qt::Uninitialized);
                    for (qint64 n; !stop->load() && (n = file.read(buf.data(), buf.size())) > 0;)
                        hash.addData(QByteArrayView(buf.constData(), n));
                }
                if (stop->load()) return;
                if (QString::fromLatin1(hash.result().toHex()) != want) damaged << f.name;
            }
            *bad << damaged;
            if (damaged != there.damaged && QFileInfo::exists(p.folder + QStringLiteral("/installed.json"))) {
                there.damaged = damaged;        // known after a restart too
                AiStore::write(p.entry, p.folder, there);
            }
        }
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    connect(t, &QThread::finished, it, [this, it, stop, bad]() {
        it->m_check.reset();
        if (!stop->load()) {
            if (bad->isEmpty()) it->m_note = QStringLiteral("All files are as they should be.");
            else it->m_error = QStringLiteral("Damaged: %1. Download it again.").arg(bad->join(QStringLiteral(", ")));
        }
        scanAll();
    });
    t->start(QThread::LowPriority);
}
