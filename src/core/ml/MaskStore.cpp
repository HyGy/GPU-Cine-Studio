#include "MaskStore.h"
#include <cmath>

int MaskStore::add(const QImage &gray)
{
    const QMutexLocker l(&m_mutex);
    m_masks.insert(m_next, gray);
    return m_next++;
}

void MaskStore::drop(int id) { const QMutexLocker l(&m_mutex); m_masks.remove(id); }
void MaskStore::dropTrack(int id) { const QMutexLocker l(&m_mutex); m_tracks.remove(id); }
int MaskStore::frames(int id) const { const QMutexLocker l(&m_mutex); return int(m_tracks.value(id).frames.size()); }

int MaskStore::beginTrack(const QSize &picture, int base)
{
    const QMutexLocker l(&m_mutex);
    Track t = m_tracks.value(base);                 // (the masks themselves are shared, not copied)
    t.picture = picture;
    m_tracks.insert(m_next, t);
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
        t->gap = std::clamp<qint64>(b - a, 4000, 200000);
    }
    t->frames.insert(us, f);
}

QString MaskStore::nameAt(int id, double seconds) const
{
    const QMutexLocker l(&m_mutex);
    const auto t = m_tracks.constFind(id);
    if (t == m_tracks.constEnd() || t->frames.isEmpty()) return {};
    const qint64 us = std::llround(seconds * 1e6) + 1000;
    auto i = t->frames.upperBound(us);              // the picture shown then is the last one that began
    if (i != t->frames.constBegin() && us - std::prev(i).key() < t->gap * 3 / 2) --i;
    // (the first one of a track begins where the playhead was, maybe in the middle of the picture)
    else if (i == t->frames.constEnd() || i.key() - us > t->gap) return {};
    return QStringLiteral("t%1-%2").arg(id).arg(i.key());
}

QList<QPointF> MaskStore::ranges(int id) const
{
    const QMutexLocker l(&m_mutex);
    const auto t = m_tracks.constFind(id);
    QList<QPointF> out;
    if (t == m_tracks.constEnd()) return out;
    qint64 last = 0;
    for (auto i = t->frames.keyBegin(); i != t->frames.keyEnd(); last = *i, ++i) {
        if (out.isEmpty() || *i - last > t->gap * 5 / 2) out << QPointF(double(*i) / 1e6, 0);
        out.last().setY(double(*i + t->gap) / 1e6);
    }
    return out;
}

QImage MaskStore::gray(const QString &name) const
{
    if (!name.startsWith(QLatin1Char('t'))) { const QMutexLocker l(&m_mutex); return m_masks.value(name.toInt()); }
    Frame f;
    QSize picture;
    {
        const QMutexLocker l(&m_mutex);
        const qsizetype dash = name.indexOf(QLatin1Char('-'));
        const auto t = m_tracks.constFind(name.mid(1, dash - 1).toInt());
        if (dash < 0 || t == m_tracks.constEnd()) return {};
        const auto i = t->frames.constFind(name.mid(dash + 1).toLongLong());
        if (i == t->frames.constEnd()) return {};
        f = *i;
        picture = t->picture;
    }
    const QByteArray v = qUncompress(f.packed);
    if (f.n < 1 || v.size() != qsizetype(f.n) * f.n) return {};
    return MaskMath::gray(MaskMath::place(MaskMath::certainty(v).data(), f.n, f.cut, picture));
}
