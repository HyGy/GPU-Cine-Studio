#include "MaskStore.h"
#include "../gl/gstobjectmask.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <cmath>
#include <cstring>

namespace {
constexpr int kBucket = 1000;                       // files in one folder
const QString kFolder = QStringLiteral("masks");

struct File                                         // an open mask file
{
    GccObjFile *f = nullptr;
    explicit File(const QString &path) { if (!path.isEmpty()) f = gcc_obj_file_get(QFile::encodeName(path).constData(), nullptr); }
    ~File() { gcc_obj_file_unref(f); }
    File(const File &) = delete;
    File &operator=(const File &) = delete;
};

// from, to (s) of the parts where frames follow each other
QList<QPointF> parts(const QList<qint64> &times, qint64 gap)
{
    QList<QPointF> out;
    qint64 last = 0;
    for (const qint64 us : times) {
        if (out.isEmpty() || us - last > gap * 5 / 2) out << QPointF(double(us) / 1e6, 0);
        out.last().setY(double(us + gap) / 1e6);
        last = us;
    }
    return out;
}
}

MaskStore::Frame MaskStore::whole(const QImage &g, const QSize &picture)
{
    QByteArray v(qsizetype(g.width()) * g.height(), 0);
    for (int y = 0; y < g.height(); ++y) std::memcpy(v.data() + qsizetype(y) * g.width(), g.constScanLine(y), size_t(g.width()));
    return {{0, 0, double(picture.width()), double(picture.height())}, g.width(), g.height(), qCompress(v, 1), true};
}

// ---- files -----------------------------------------------------------------

void MaskStore::setDir(const QString &dir) { const QMutexLocker l(&m_mutex); m_dir = dir; m_moves.clear(); }

QString MaskStore::folder() const { const QMutexLocker l(&m_mutex); return m_dir.isEmpty() ? QString() : m_dir + QLatin1Char('/') + kFolder; }

QString MaskStore::path(const QString &file) const
{
    const QMutexLocker l(&m_mutex);
    // only ever below the project's own folder of masks
    const QString clean = QDir::cleanPath(file);
    return m_dir.isEmpty() || !clean.startsWith(kFolder + QLatin1Char('/')) ? QString() : m_dir + QLatin1Char('/') + clean;
}

QString MaskStore::newFile(const QString &media) const
{
    static const QRegularExpression odd(QStringLiteral("[^\\w.-]+"), QRegularExpression::UseUnicodePropertiesOption);
    static QMutex one;
    static qint64 last = 0;
    qint64 n = QDateTime::currentMSecsSinceEpoch();
    { const QMutexLocker l(&one); n = last = std::max(n, last + 1); }
    int b = 0;
    const auto folder = [&b] { return kFolder + QStringLiteral("/%1").arg(b, 3, 10, QLatin1Char('0')); };
    while (QDir(path(folder())).entryList(QDir::Files).size() >= kBucket) ++b;
    return folder() + QLatin1Char('/') + QFileInfo(media).completeBaseName().replace(odd, QStringLiteral("_")).left(60) + QLatin1Char('_')
        + QString::number(n, 36) + QStringLiteral(".gcsmask");
}

QString MaskStore::write(const QString &path, const QString &name, const QSize &picture, qint64 gap, const QMap<qint64, Frame> &frames)
{
    if (path.isEmpty()) return QStringLiteral("Save the project first: masks are kept in its folder.");
    const QByteArray title = name.toUtf8();
    const GccObjHead head{guint32(picture.width()), guint32(picture.height()), guint32(frames.size()), guint32(title.size()), std::max<qint64>(1, gap)};
    guint64 at = 8 + sizeof(head) + sizeof(GccObjEntry) * guint64(frames.size()) + guint64(title.size());
    QDir().mkpath(QFileInfo(path).path());
    QSaveFile f(path);
    bool ok = f.open(QIODevice::WriteOnly);
    const auto put = [&](const void *d, qint64 n) { ok = ok && f.write(static_cast<const char *>(d), n) == n; };
    put(GCC_OBJ_MAGIC, 8);
    put(&head, sizeof(head));
    // (qCompress: four bytes with the length, then a zlib stream)
    for (auto i = frames.begin(); i != frames.end(); ++i) {
        const GccObjEntry e{i.key(), i->cut.x, i->cut.y, i->cut.w, i->cut.h, guint32(i->w), guint32(i->h), guint32(i->packed.size() - 4), guint32(i->seen), at};
        put(&e, sizeof(e));
        at += e.len;
    }
    put(title.constData(), title.size());
    for (const Frame &m : frames) put(m.packed.constData() + 4, m.packed.size() - 4);
    if (ok && f.commit()) return {};
    qWarning().noquote() << "MaskStore: cannot write" << path << f.errorString();
    return QStringLiteral("The mask cannot be written into the project's folder: ") + f.errorString();
}

bool MaskStore::has(const QString &file) const { return QFileInfo::exists(path(file)); }

QVariantList MaskStore::files() const
{
    QString dir;
    { const QMutexLocker l(&m_mutex); dir = m_dir; }
    QVariantList out;
    if (dir.isEmpty()) return out;
    QDirIterator it(dir + QLatin1Char('/') + kFolder, {QStringLiteral("*.gcsmask")}, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        QString name;
        if (const File f(p); f.f) { gchar *n = gcc_obj_file_name(f.f); name = QString::fromUtf8(n); g_free(n); }
        out << QVariantMap{{QStringLiteral("file"), p.mid(dir.size() + 1)}, {QStringLiteral("name"), name}, {QStringLiteral("bytes"), double(it.fileInfo().size())}};
    }
    return out;
}

bool MaskStore::copyTo(const QString &to)
{
    QString from;
    { const QMutexLocker l(&m_mutex); from = m_dir; m_dir = to; if (!from.isEmpty() && from != to) m_moves << qMakePair(from, to); }
    if (from.isEmpty() || from == to) return true;
    bool ok = true;
    QDirIterator it(from + QLatin1Char('/') + kFolder, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next(), there = to + p.mid(from.size());
        if (QFile::exists(there)) continue;
        ok = QDir().mkpath(QFileInfo(there).path()) && QFile::copy(p, there) && ok;
    }
    return ok;
}

// ---- in memory -------------------------------------------------------------

int MaskStore::add(const QImage &gray)
{
    const QMutexLocker l(&m_mutex);
    m_masks.insert(m_next, gray);
    return m_next++;
}

void MaskStore::drop(int id) { const QMutexLocker l(&m_mutex); m_masks.remove(id); }
void MaskStore::dropTrack(int id) { const QMutexLocker l(&m_mutex); m_tracks.remove(id); }
int MaskStore::frames(int id) const { const QMutexLocker l(&m_mutex); return int(m_tracks.value(id).frames.size()); }

int MaskStore::beginTrack(const QSize &picture)
{
    const QMutexLocker l(&m_mutex);
    m_tracks.insert(m_next, {picture, {}});
    return m_next++;
}

void MaskStore::put(int id, qint64 us, const Frame &f, qint64 before)
{
    const QMutexLocker l(&m_mutex);
    const auto t = m_tracks.find(id);
    if (t == m_tracks.end()) return;
    if (before >= 0 && before != us) {
        const qint64 a = std::min(before, us), b = std::max(before, us);
        for (auto i = t->frames.upperBound(a); i != t->frames.end() && i.key() < b;) i = t->frames.erase(i);
        // (the first one begins where the playhead was, maybe in the middle of a frame)
        t->gap = std::clamp<qint64>(t->frames.size() > 2 ? std::max(t->gap, b - a) : b - a, 4000, 200000);
    }
    t->frames.insert(us, f);
}

QString MaskStore::save(int id, const QString &path, const QString &name) const
{
    Track t;
    QString to = path;
    {
        const QMutexLocker l(&m_mutex);
        t = m_tracks.value(id);
        for (const auto &[from, now] : m_moves) if (to.startsWith(from + QLatin1Char('/'))) to = now + to.mid(from.size());
    }
    return write(to, name, t.picture, t.gap, t.frames);
}

QString MaskStore::nameAt(int id, double seconds) const
{
    const QMutexLocker l(&m_mutex);
    const auto t = m_tracks.constFind(id);
    if (t == m_tracks.constEnd()) return {};
    std::vector<GccObjEntry> e;
    for (auto i = t->frames.keyBegin(); i != t->frames.keyEnd(); ++i) e.push_back({*i, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    const int i = gcc_obj_at(e.data(), guint(e.size()), t->gap, seconds, FALSE);
    return i < 0 ? QString() : QStringLiteral("t%1#%2").arg(id).arg(e[size_t(i)].us);
}

QList<QPointF> MaskStore::ranges(int id) const
{
    const QMutexLocker l(&m_mutex);
    const Track t = m_tracks.value(id);
    return parts(t.frames.keys(), t.gap);
}

// ---- what counts -----------------------------------------------------------

QString MaskStore::nameAt(const QStringList &files, double seconds) const
{
    QString beside;          // as the grade does it: the very frame in any file, before the frame beside in a later one
    for (qsizetype i = files.size(); i-- > 0;) {
        const File f(path(files[i]));
        const int k = f.f ? gcc_obj_file_at(f.f, seconds, FALSE) : -1;
        if (k < 0) continue;
        const qint64 us = gcc_obj_file_entry(f.f, guint(k))->us;
        const QString name = files[i] + QLatin1Char('#') + QString::number(us);
        if (gcc_obj_is_frame(us, gcc_obj_file_head(f.f)->gap, seconds, FALSE)) return name;
        if (beside.isEmpty()) beside = name;
    }
    return beside;
}

QList<QPointF> MaskStore::ranges(const QStringList &files) const
{
    QList<QPointF> out;
    for (const QString &p : files) {
        const File f(path(p));
        if (!f.f) continue;
        const GccObjHead *h = gcc_obj_file_head(f.f);
        QList<qint64> times;
        for (guint i = 0; i < h->count; ++i) times << gcc_obj_file_entry(f.f, i)->us;
        out << parts(times, h->gap);
    }
    std::sort(out.begin(), out.end(), [](const QPointF &a, const QPointF &b) { return a.x() < b.x(); });
    QList<QPointF> one;                             // those that touch are one
    for (const QPointF &r : std::as_const(out)) {
        if (!one.isEmpty() && r.x() <= one.last().y() + 0.05) one.last().setY(std::max(one.last().y(), r.y()));
        else one << r;
    }
    return one;
}

QList<qint64> MaskStore::times(const QString &file, qint64 *gap) const
{
    QList<qint64> out;
    const File f(path(file));
    if (!f.f) return out;
    const GccObjHead *h = gcc_obj_file_head(f.f);
    if (gap) *gap = h->gap;
    for (guint i = 0; i < h->count; ++i) out << gcc_obj_file_entry(f.f, i)->us;
    return out;
}

MaskStore::Raw MaskStore::raw(const QString &name) const
{
    const qsizetype hash = name.lastIndexOf(QLatin1Char('#'));
    if (hash < 0) {
        QImage g;
        { const QMutexLocker l(&m_mutex); g = m_masks.value(name.toInt()); }
        if (g.isNull()) return {};
        const Frame f = whole(g, g.size());
        return {g.size(), f.cut, f.w, f.h, qUncompress(f.packed)};
    }
    const qint64 us = name.mid(hash + 1).toLongLong();
    const QString of = name.left(hash);
    if (!of.contains(QLatin1Char('/'))) {
        Frame f;
        QSize picture;
        {
            const QMutexLocker l(&m_mutex);
            const auto t = m_tracks.constFind(of.mid(1).toInt());
            if (t == m_tracks.constEnd() || !t->frames.contains(us)) return {};
            f = t->frames.value(us);
            picture = t->picture;
        }
        const QByteArray v = qUncompress(f.packed);
        return v.isEmpty() || v.size() != qsizetype(f.w) * f.h ? Raw() : Raw{picture, f.cut, f.w, f.h, v, f.seen};
    }
    const File f(path(of));
    const int i = f.f ? gcc_obj_file_at(f.f, double(us) / 1e6, FALSE) : -1;
    if (i < 0) return {};
    const GccObjEntry *e = gcc_obj_file_entry(f.f, guint(i));
    guint8 *v = gcc_obj_file_load(f.f, i);
    if (!v) return {};
    const Raw r{{int(gcc_obj_file_head(f.f)->width), int(gcc_obj_file_head(f.f)->height)}, {e->x, e->y, e->w, e->h}, int(e->mw), int(e->mh),
                QByteArray(reinterpret_cast<const char *>(v), qsizetype(e->mw) * e->mh), e->seen != 0};
    g_free(v);
    return r;
}

QImage MaskStore::gray(const QString &name) const
{
    const Raw r = raw(name);
    return r.v.isEmpty() ? QImage() : MaskMath::gray(MaskMath::place(MaskMath::certainty(r.v).data(), r.w, r.h, r.cut, r.picture));
}

QImage MaskStore::overlay(const QString &name, double grow, double soft, bool invert, QRgb tint) const
{
    const Raw r = raw(name);
    if (r.v.isEmpty()) return {};
    auto *v = static_cast<guint8 *>(g_malloc(gsize(r.v.size())));
    std::memcpy(v, r.v.constData(), size_t(r.v.size()));
    const GccObjEntry e{0, r.cut.x, r.cut.y, r.cut.w, r.cut.h, guint32(r.w), guint32(r.h), 0, 1, 0};
    GccObjField *f = gcc_obj_field_new(v, &e, guint(r.picture.width()), guint(r.picture.height()), grow, soft);
    MaskMath::Mask m;
    const QSize s = MaskMath::workSize(r.picture);
    m.w = s.width();
    m.h = s.height();
    m.v.resize(size_t(m.w) * size_t(m.h));
    for (int y = 0; y < m.h; ++y)
        for (int x = 0; x < m.w; ++x) m.v[size_t(y) * size_t(m.w) + size_t(x)] = gcc_obj_field_at(f, (float(x) + 0.5f) / float(m.w), (float(y) + 0.5f) / float(m.h));
    gcc_obj_field_unref(f);
    return MaskMath::coloured(m, invert, tint);
}
