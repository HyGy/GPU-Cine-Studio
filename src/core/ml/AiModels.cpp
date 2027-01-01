#include "AiModels.h"
#include "HalfPrecision.h"
#include "core/AppPaths.h"

#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSettings>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QLockFile>
#include <QPointer>
#include <QProcess>
#include <QSaveFile>
#include <QStorageInfo>
#include <algorithm>
#include <utility>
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
    for (const QString &list : {QStringLiteral(":/ml/buzzasr.json"), QStringLiteral(":/ml/tinyasr.json")}) {    // (made by scripts/make-*-list.py)
        QFile languages(list);
        if (!languages.open(QIODevice::ReadOnly)) continue;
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
                 : e.task == QLatin1String("clean-voice") ? QStringLiteral("Clean Voice effect (Audio Effects)")
                 : e.task == QLatin1String("object-mask") ? QStringLiteral("Object Mask (Colour tab)")
                 : e.task == QLatin1String("picture-parts") ? QStringLiteral("Stabilisation: parts of the picture")
                 : e.task == QLatin1String("depth") ? QStringLiteral("Stabilisation: distance")
                 : e.task == QLatin1String("motion") ? QStringLiteral("Stabilisation: motion")
                 : e.task == QLatin1String("mask-edges") ? QStringLiteral("Object Mask: fine edges (Colour tab)") : e.task},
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
    m_testMemory = QJsonDocument::fromJson(catalogue.toUtf8()).object().value(QLatin1String("testVideoMemory")).toDouble();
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
    readHalf(it);
    emit it->changed();
}

void AiModels::scanAll()
{
    for (AiModelItem *it : std::as_const(m_items)) scan(it);
    const qint64 used = AiStore::bytesIn(AiStore::modelsDir()) + AiStore::bytesIn(AiStore::runtimesDir());
    if (used != m_used) { m_used = used; emit usedChanged(); }
}

void AiModels::refresh() { askVideoMemory(); scanAll(); }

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
    const QString one = name.isEmpty() ? e->files.first().name : name;
    if (e->halves.contains(one)) {
        const QString half = AiStore::halfFolder(AiStore::folder(*e, false)) + QLatin1Char('/') + one;
        if (find(id)->m_half.value(QStringLiteral("uses")) == QLatin1String("half") && QFileInfo::exists(half)) return half;
    }
    for (const AiFile &f : e->files)
        if (f.name == one) return AiStore::folder(*e, false) + QLatin1Char('/') + f.name;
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
    if (!it->m_entry.devices.contains(QStringLiteral("gpu"))) { it->m_device = QStringLiteral("cpu"); return; }     // no choice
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
        if (deviceKey(o->m_entry) == deviceKey(it->m_entry)) { readDevice(o); readHalf(o); emit o->changed(); }
    emit devicesChanged();
}

void AiModels::setDeviceForAll(const QString &device)
{
    QSettings s;
    s.remove(kDevices);
    s.setValue(kDeviceForAll, device);
    s.sync();
    for (AiModelItem *it : std::as_const(m_items)) { readDevice(it); readHalf(it); emit it->changed(); }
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
    askVideoMemory();
    for (AiModelItem *it : std::as_const(m_items)) { readHalf(it); emit it->changed(); }
    emit devicesChanged();
}

QVariantMap AiModels::deviceFor(const QString &id) const
{
    const AiModelItem *it = find(id);
    const QString device = m_once.value(id, it ? it->m_device : QString());
    if (!it || cpuMode() || device == QLatin1String("cpu")) return {};
    for (const QVariant &g : m_gpus)
        if (g.toMap().value(QStringLiteral("id")).toString() == device) return g.toMap();
    return m_top;           // also when the chosen one is no longer in the computer
}

QVariantList AiModels::otherGpus(const QString &id) const
{
    QVariantList out;
    if (cpuMode()) return out;
    const auto same = [](const QVariantMap &a, const QVariantMap &b) {
        return a.value(QStringLiteral("vendors")) == b.value(QStringLiteral("vendors")) && a.value(QStringLiteral("deviceId")) == b.value(QStringLiteral("deviceId"));
    };
    const QVariantMap now = deviceFor(id);
    for (const QVariant &v : m_gpus) {
        const QVariantMap g = v.toMap();
        if (!same(g, now)) out << QVariantMap{{QStringLiteral("id"), g.value(QStringLiteral("id"))}, {QStringLiteral("name"), g.value(QStringLiteral("name"))}};
    }
    return out;
}

void AiModels::useGpuOnce(const QString &id, const QString &device)
{
    if (device.isEmpty()) m_once.remove(id);
    else m_once.insert(id, device);
}

// ---- download --------------------------------------------------------------

void AiModels::download(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check || isReady(id)) return;
    enqueue(it);
}

void AiModels::downloadOriginal(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check || !isReady(id) || it->m_half.value(QStringLiteral("original")).toBool()) return;
    it->m_originals = true;
    enqueue(it);
}

void AiModels::enqueue(AiModelItem *it)
{
    const QString id = it->modelId();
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
    auto parts = partsOf(it->m_entry);
    parts.first().originals = std::exchange(it->m_originals, false);
    m_download = std::make_unique<AiDownload>(parts, &m_net);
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
    it->m_waiting = it->m_originals = false;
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

static QString sha256(const QString &path, const std::atomic_bool &stop)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (file.open(QIODevice::ReadOnly)) {
        QByteArray buf(1024 * 1024, Qt::Uninitialized);
        for (qint64 n; !stop.load() && (n = file.read(buf.data(), buf.size())) > 0;)
            hash.addData(QByteArrayView(buf.constData(), n));
    }
    return QString::fromLatin1(hash.result().toHex());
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
                if (there.replaced.contains(f.name)) continue;
                QString want = f.sha256;
                for (const AiFile &c : p.entry.files) if (c.name == f.name) want = c.sha256;
                const QString sum = sha256(p.folder + QLatin1Char('/') + f.name, *stop);
                if (stop->load()) return;
                if (sum != want) damaged << f.name;
            }
            for (const AiFile &f : std::as_const(there.halves)) {
                const QString sum = sha256(AiStore::halfFolder(p.folder) + QLatin1Char('/') + f.name, *stop);
                if (stop->load()) return;
                if (sum == f.sha256) continue;
                QDir(AiStore::halfFolder(p.folder)).removeRecursively();        // made again at any time
                *bad << QStringLiteral("half/") + f.name;
                break;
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

// ---- 16-bit numbers --------------------------------------------------------

namespace { const QString kHalf = QStringLiteral("ai/half/"); }

void AiModels::readHalf(AiModelItem *it)
{
    const AiEntry &e = it->m_entry;
    it->m_half.clear();
    if (e.halves.isEmpty()) return;
    const AiStore::Installed there = AiStore::read(e, AiStore::folder(e, false));
    qint64 whole = 0, half = 0;
    for (const AiFile &f : e.files) if (e.halves.contains(f.name)) whole += f.size;
    for (const AiFile &f : there.halves) half += f.size;
    const bool made = !there.halves.isEmpty(), original = there.replaced.isEmpty();
    const bool gpu = !cpuMode() && it->m_device != QLatin1String("cpu");
    // (a processor has no use of 16-bit numbers: it makes 32-bit ones of them again)
    const bool uses = made && (!original || (gpu && QSettings().value(kHalf + e.id, true).toBool()));
    const double have = gpu ? videoMemory(it) : 0;
    constexpr double kEditor = 4500;                    // MB: the program itself with a 4K project, the desktop, a browser
    const bool small = gpu && (have > 0 ? have < e.videoMemory + kEditor : e.videoMemory > 4000);
    const auto gb = [](double mb) { return QString::number(mb / 1024, 'f', 1); };
    const QString needs = QStringLiteral("the original takes about %1 GB of video memory").arg(gb(e.videoMemory));
    it->m_half = {
        {QStringLiteral("made"), made}, {QStringLiteral("original"), original},
        {QStringLiteral("uses"), uses ? QStringLiteral("half") : QStringLiteral("original")},
        {QStringLiteral("size"), AiStore::sizeText(made ? half : whole / 2)}, {QStringLiteral("originalSize"), AiStore::sizeText(whole)},
        {QStringLiteral("advised"), small},
        {QStringLiteral("advice"),
         !gpu ? QStringLiteral("Not needed: this model runs on the CPU, which gains nothing from it.")
         : small ? QStringLiteral("Recommended: %1%2.").arg(needs, have > 0 ? QStringLiteral(", this graphics card has %1 GB in all").arg(gb(have)) : QString())
                 : QStringLiteral("Not needed: %1, that fits.").arg(needs)}};
}

double AiModels::videoMemory(const AiModelItem *it) const
{
    if (m_testMemory > 0) return m_testMemory;
    const QVariantMap g = deviceFor(it->modelId());
    const QVariantList vendors = g.value(QStringLiteral("vendors")).toList();
    if (vendors.contains(0x10de)) return m_nvidiaMemory;
    if (!vendors.contains(0x1002)) return 0;
    const QDir drm(QStringLiteral("/sys/class/drm"));
    for (const QString &card : drm.entryList({QStringLiteral("card*")}, QDir::Dirs)) {
        QFile id(drm.filePath(card + QStringLiteral("/device/device"))), all(drm.filePath(card + QStringLiteral("/device/mem_info_vram_total")));
        if (id.open(QIODevice::ReadOnly) && id.readAll().trimmed().toInt(nullptr, 0) == g.value(QStringLiteral("deviceId")).toInt() && all.open(QIODevice::ReadOnly))
            return all.readAll().trimmed().toDouble() / (1024 * 1024);
    }
    return 0;
}

void AiModels::askVideoMemory()
{
    const bool nvidia = std::any_of(m_gpus.begin(), m_gpus.end(), [](const QVariant &g) { return g.toMap().value(QStringLiteral("vendors")).toList().contains(0x10de); });
    if (cpuMode() || !nvidia || std::exchange(m_nvidiaAsked, true)) return;
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p]() {
        m_nvidiaMemory = p->readAllStandardOutput().split('\n').first().trimmed().toDouble();
        p->deleteLater();
        for (AiModelItem *it : std::as_const(m_items)) { readHalf(it); emit it->changed(); }
    });
    connect(p, &QProcess::errorOccurred, p, &QObject::deleteLater);
    p->start(QStringLiteral("nvidia-smi"), {QStringLiteral("--query-gpu=memory.total"), QStringLiteral("--format=csv,noheader,nounits")});
}

void AiModels::useHalf(const QString &id, bool on)
{
    AiModelItem *it = find(id);
    if (!it || it->m_half.isEmpty()) return;
    QSettings().setValue(kHalf + id, on);
    readHalf(it);
    emit it->changed();
    emit filesChanged(id);
}

void AiModels::makeHalf(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check || !isReady(id) || it->m_half.isEmpty() || !it->m_half.value(QStringLiteral("original")).toBool()) return;
    auto stop = std::make_shared<std::atomic_bool>(false);
    auto error = std::make_shared<QString>();
    it->m_check = stop;
    it->m_state = QStringLiteral("converting");
    it->m_error.clear();
    it->m_note.clear();
    it->m_done = 0;
    it->m_total = 1000;
    emit it->changed();
    QThread *t = QThread::create([e = it->m_entry, folder = AiStore::folder(it->m_entry, false), stop, error, item = QPointer<AiModelItem>(it)]() {
        QDir().mkpath(AiStore::lockDir());
        QLockFile lock(AiStore::lockDir() + QLatin1Char('/') + e.id + QStringLiteral(".lock"));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) { *error = QStringLiteral("%1 is in use in another window of the program.").arg(e.name); return; }
        const QString to = AiStore::halfFolder(folder);
        QDir(to).removeRecursively();
        qint64 all = 0, before = 0;
        for (const AiFile &f : e.files) if (e.halves.contains(f.name)) all += f.size;
        if (!QDir().mkpath(to)) *error = QStringLiteral("Cannot write to ") + to;
        else if (QStorageInfo(to).bytesAvailable() < all / 2 + 500000000)
            *error = QStringLiteral("Not enough free disk space: %1 needed.").arg(AiStore::sizeText(all / 2 + 500000000));
        QList<AiFile> made;
        QElapsedTimer shown;
        shown.start();
        for (const AiFile &f : e.files) {
            if (!e.halves.contains(f.name) || !error->isEmpty()) continue;
            const QString path = to + QLatin1Char('/') + f.name;
            const QString why = HalfPrecision::convert(folder + QLatin1Char('/') + f.name, path, *stop, [&](double p) {
                if (shown.elapsed() < 100) return;
                shown.restart();
                const qint64 done = qint64(1000 * (double(before) + p * double(f.size)) / double(all));
                QMetaObject::invokeMethod(item, [item, done] { if (item && item->m_check) { item->m_done = done; emit item->changed(); } }, Qt::QueuedConnection);
            });
            if (!why.isEmpty()) { *error = QStringLiteral("The faster version could not be made: %1 (%2).").arg(why, f.name); break; }
            AiFile h;
            h.name = f.name;
            h.size = QFileInfo(path).size();
            h.sha256 = sha256(path, *stop);
            made << h;
            before += f.size;
        }
        if (error->isEmpty() && !stop->load() && !AiStore::writeHalves(folder, made)) *error = QStringLiteral("Cannot write to ") + to;
        if (!error->isEmpty() || stop->load()) QDir(to).removeRecursively();
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    connect(t, &QThread::finished, it, [this, it, id, stop, error]() {
        it->m_check.reset();
        if (!stop->load()) {
            it->m_error = *error;
            if (error->isEmpty()) {
                QSettings().setValue(kHalf + id, true);
                it->m_note = QStringLiteral("The faster version is ready and in use. The original can be deleted to save disk space.");
            }
        }
        scanAll();
        emit filesChanged(id);
    });
    t->start(QThread::LowPriority);
}

void AiModels::removeHalf(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check || !it->m_half.value(QStringLiteral("original")).toBool()) return;
    QDir(AiStore::halfFolder(AiStore::folder(it->m_entry, false))).removeRecursively();
    it->m_error.clear();
    it->m_note = QStringLiteral("The faster version was deleted, the original is in use.");
    scanAll();
    emit filesChanged(id);
}

void AiModels::removeOriginal(const QString &id)
{
    AiModelItem *it = find(id);
    if (!it || m_queue.contains(id) || it->m_check) return;
    const QString folder = AiStore::folder(it->m_entry, false);
    const AiStore::Installed there = AiStore::read(it->m_entry, folder);
    if (there.state != AiStore::Installed::Ready) return;
    for (const AiFile &f : there.halves) QFile::remove(folder + QLatin1Char('/') + f.name);
    it->m_error.clear();
    it->m_note = QStringLiteral("The original was deleted, the faster version is in use.");
    scanAll();
    emit filesChanged(id);
}
