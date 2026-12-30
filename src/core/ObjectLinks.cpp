#include "ObjectLinks.h"
#include "TrackBetween.h"
#include "PictureTurn.h"
#include "gl/gstobjectmask.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <future>
#include <map>
#include <thread>

#define S(x) QStringLiteral(x)

namespace {
ObjectLinks *s_links = nullptr;

QString plain(const QString &path) { return path.startsWith(QLatin1String("file://")) ? QUrl(path).toLocalFile() : path; }

struct Way { QSizeF picture; qint64 gap = 40000; struct At { qint64 us; double x, y, size; }; QVector<At> at; };

// A mask file never changes, so it is read once.
std::shared_ptr<const Way> wayOf(const QString &path)
{
    static QMutex lock;
    static QHash<QString, std::shared_ptr<const Way>> known;
    { const QMutexLocker l(&lock); if (const auto w = known.value(path)) return w; }
    GccObjFile *f = gcc_obj_file_get(QFile::encodeName(path).constData(), nullptr);
    if (!f) return {};
    const GccObjHead *h = gcc_obj_file_head(f);
    auto w = std::make_shared<Way>();
    w->picture = QSizeF(h->width, h->height);
    w->gap = h->gap;
    w->at.resize(h->count);
    const auto work = [&](guint first, guint step) {
        for (guint i = first; i < h->count; i += step) {
            const GccObjEntry *e = gcc_obj_file_entry(f, i);
            Way::At a{e->us, 0, 0, 0};
            if (guint8 *v = gcc_obj_file_load(f, int(i))) {
                double n = 0, sx = 0, sy = 0;
                for (guint y = 0; y < e->mh; ++y) {
                    const guint8 *l = v + size_t(y) * e->mw;
                    int c = 0;
                    qint64 at = 0;
                    for (guint x = 0; x < e->mw; ++x) if (l[x] > 127) { ++c; at += x; }
                    n += c;
                    sx += double(at);
                    sy += double(c) * y;
                }
                g_free(v);
                if (n >= 4) {
                    a.x = (e->x + (sx / n + 0.5) / e->mw * e->w) / h->width;
                    a.y = (e->y + (sy / n + 0.5) / e->mh * e->h) / h->height;
                    a.size = std::sqrt(n / (double(e->mw) * e->mh) * e->w * e->h / (double(h->width) * h->height));
                }
            }
            w->at[int(i)] = a;
        }
    };
    const guint threads = std::clamp<guint>(std::thread::hardware_concurrency() / 2, 1, 8);
    std::vector<std::future<void>> parts;
    w->at.data();                                       // (not shared while the threads write)
    for (guint i = 0; i < threads; ++i) parts.push_back(std::async(std::launch::async, work, i, threads));
    for (auto &p : parts) p.get();
    gcc_obj_file_unref(f);
    const QMutexLocker l(&lock);
    known.insert(path, w);
    return w;
}

using PictureTurn::valueAt;

const char *const kPlace[] = {"fposx", "fposy", "fwidth", "fheight"};
bool nowhere(const QVariantMap &p)                      // a Position and Zoom that nobody has set
{
    return std::all_of(std::begin(kPlace), std::end(kPlace), [&](const char *n) { const QVariant v = p.value(QLatin1String(n)); return v.typeId() != QMetaType::QVariantMap && v.toDouble() == 0; });
}

QVariantList effectsOf(const QVariantMap &clip) { return QJsonDocument::fromJson(clip.value(S("effects")).toString().toUtf8()).array().toVariantList(); }
QVariantMap placeOf(const QVariantList &effects)
{
    for (const QVariant &v : effects) {
        const QVariantMap e = v.toMap();
        if (e.value(S("type")) == S("transform") && e.value(S("enabled"), true).toBool() && !nowhere(e.value(S("params")).toMap())) return e.value(S("params")).toMap();
    }
    return {};
}

struct Piece                                            // a clip that shows the recording under the title
{
    double start, end, off, speed;
    int track;
    QVariantMap place;
    QVariantList effects;                               // (its Flips and Rotates, those of the grade too)
    double media(double t) const { return off + (t - start) * speed; }
    double time(double m) const { return start + (m - off) / speed; }
};
struct Spot { double t, x, y, big; };                   // on the canvas; big: the logarithm of its size
}

ObjectLinks::ObjectLinks(QObject *parent) : QObject(parent) { s_links = this; }
ObjectLinks::~ObjectLinks() { s_links = nullptr; }

void ObjectLinks::setObjects(const QVariantList &objects)
{
    m_objects.clear();
    for (const QVariant &v : objects) {
        const QJsonObject o = QJsonObject::fromVariantMap(v.toMap());
        m_objects.insert(o.value(S("id")).toString(), o);
    }
}

QVector<double> ObjectLinks::even(const QVector<double> &t, const QVector<double> &v, double sigma)
{
    const qsizetype n = t.size();
    if (!(sigma > 0) || n < 3) return v;
    QVector<double> out(n);
    for (qsizetype i = 0; i < n; ++i) {
        double w = 0, wd = 0, wdd = 0, wv = 0, wdv = 0;
        const auto add = [&](qsizetype k) {
            const double d = t[k] - t[i];
            if (std::abs(d) > 3 * sigma) return false;
            const double g = std::exp(-d * d / (2 * sigma * sigma));
            w += g; wd += g * d; wdd += g * d * d; wv += g * v[k]; wdv += g * d * v[k];
            return true;
        };
        for (qsizetype a = i; a >= 0 && add(a); --a) {}
        for (qsizetype b = i + 1; b < n && add(b); ++b) {}
        const double det = w * wdd - wd * wd;
        out[i] = det > 1e-9 * w * w * sigma * sigma ? (wdd * wv - wd * wdv) / det : wv / w;
    }
    return out;
}

QVector<ObjectLinks::Key> ObjectLinks::thin(const QVector<Key> &keys, double off)
{
    if (keys.size() < 3) return keys;
    QVector<bool> keep(keys.size(), false);
    keep.first() = keep.last() = true;
    QVector<std::pair<qsizetype, qsizetype>> todo{{0, keys.size() - 1}};
    while (!todo.isEmpty()) {
        const auto [p, q] = todo.takeLast();
        const Key a = keys[p], b = keys[q];
        double worst = off;
        qsizetype at = -1;
        for (qsizetype i = p + 1; i < q; ++i) {
            const double d = std::abs(keys[i].v - (a.v + (b.v - a.v) * (keys[i].t - a.t) / std::max(1e-9, b.t - a.t)));
            if (d > worst) { worst = d; at = i; }
        }
        if (at >= 0) { keep[at] = true; todo << std::pair(p, at) << std::pair(at, q); }
    }
    QVector<Key> out;
    for (qsizetype i = 0; i < keys.size(); ++i) if (keep[i]) out << keys[i];
    return out;
}

QVector<ObjectLinks::Seen> ObjectLinks::motion(const QStringList &paths, double from, double to, QSizeF *picture)
{
    // the frames, each from the last file that has it (two trackings count the same frame a little apart)
    std::map<qint64, Seen> frames;
    for (const QString &p : paths) {
        const auto w = wayOf(p);
        if (!w) continue;
        if (picture) *picture = w->picture;
        auto i = std::lower_bound(w->at.begin(), w->at.end(), from - 1e-4, [](const Way::At &a, double t) { return double(a.us) / 1e6 < t; });
        for (; i != w->at.end() && double(i->us) / 1e6 <= to + 1e-4; ++i) {
            for (auto k = frames.lower_bound(i->us - w->gap / 2); k != frames.end() && k->first <= i->us + w->gap / 2;) k = frames.erase(k);
            frames[i->us] = {double(i->us) / 1e6, i->x, i->y, i->size};
        }
    }
    QVector<Seen> out;
    for (const auto &[us, s] : frames) if (s.size > 0) out << s;
    return out;
}

QVariantMap ObjectLinks::follow(const QVariantMap &title, const QVariantList &clips, const QVariantMap &f, const QVariantMap &params,
                                double now, double w, double h, const QString &projectDir) const
{
    const auto no = [](const QString &why) { return QVariantMap{{S("why"), why}}; };
    QString media;
    QJsonArray layers;
    if (const QVariantMap t = f.value(S("track")).toMap(); !t.isEmpty()) {
        media = plain(t.value(S("media")).toString());
        layers = QJsonArray::fromVariantList(t.value(S("layers")).toList());
    } else {
        const auto o = m_objects.constFind(f.value(S("object")).toString());
        if (o == m_objects.constEnd()) return no(S("The object is not there any more."));
        media = plain(o->value(S("media")).toString());
        layers = o->value(S("layers")).toArray();
    }
    QStringList files;
    for (const QJsonValue &l : std::as_const(layers)) {
        const QString p = QDir::cleanPath(l.toObject().value(S("file")).toString());
        files << (p.startsWith(QLatin1Char('/')) ? p : projectDir + QLatin1Char('/') + p);
    }

    const double begin = title.value(S("startTime")).toDouble(), end = begin + title.value(S("durationSeconds")).toDouble(), own = title.value(S("sourceOffset")).toDouble();
    QVector<Piece> pieces;
    for (const QVariant &v : clips) {
        const QVariantMap c = v.toMap();
        if (!c.value(S("clipKind")).toString().isEmpty() || !c.value(S("hasVideo"), true).toBool() || plain(c.value(S("itemPath")).toString()) != media) continue;
        const double s = c.value(S("startTime")).toDouble(), e = s + c.value(S("durationSeconds")).toDouble(), speed = c.value(S("speed"), 1.0).toDouble();
        if (s >= end || e <= begin) continue;
        pieces << Piece{s, e, c.value(S("sourceOffset")).toDouble(), speed > 0 ? speed : 1, c.value(S("trackId")).toString().mid(1).toInt(), placeOf(effectsOf(c)), effectsOf(c)};
    }
    if (pieces.isEmpty()) return no(S("The recording of the object is not under this title."));

    // where the object is on the canvas while `p` shows it, media time a..b
    const double soft = f.value(S("even"), 20).toDouble() / 100 * 0.5;
    const auto spots = [&](const Piece &p, double a, double b) {
        QSizeF pic(w, h);
        const double wide = 6 * soft * p.speed + 0.2;                   // (so far the neighbours count)
        const QVector<Seen> s = motion(files, a - wide, b + wide, &pic);
        const double fit = std::min(w / pic.width(), h / pic.height());     // nobody has placed it: fitted into the frame
        const double fw = pic.width() * fit, fh = pic.height() * fit;
        const double plainAt[] = {(w - fw) / 2, (h - fh) / 2, fw, fh};
        QVector<double> t, x, y, big;
        for (const Seen &o : s) {
            double at[4];
            for (int i = 0; i < 4; ++i) { const QVariant v = p.place.value(QLatin1String(kPlace[i])); at[i] = v.isValid() ? valueAt(v, o.t) : plainAt[i]; }
            const PictureTurn::Matrix m = PictureTurn::inverse(PictureTurn::ofClip(p.effects, o.t, pic.width(), pic.height()));
            t << o.t;
            x << at[0] + (m[0] * (o.x - 0.5) + m[1] * (o.y - 0.5) + 0.5) * at[2];
            y << at[1] + (m[2] * (o.x - 0.5) + m[3] * (o.y - 0.5) + 0.5) * at[3];
            big << std::log(std::max(1e-6, o.size * std::sqrt(std::abs((m[0] * m[3] - m[1] * m[2]) * at[2] * at[3]))));
        }
        x = even(t, x, soft * p.speed);
        y = even(t, y, soft * p.speed);
        big = even(t, big, 2 * soft * p.speed);
        QVector<Spot> out;
        for (qsizetype i = 0; i < t.size(); ++i) out << Spot{t[i], x[i], y[i], big[i]};
        return out;
    };

    // which piece is seen when: the upper track; in a transition the one that comes in
    QVector<double> cuts{begin, end};
    for (const Piece &p : std::as_const(pieces)) cuts << std::max(begin, p.start) << std::min(end, p.end);
    std::sort(cuts.begin(), cuts.end());
    struct Part { double a, b; const Piece *p; };
    QVector<Part> parts;
    for (qsizetype i = 1; i < cuts.size(); ++i) {
        if (cuts[i] - cuts[i - 1] < 1e-6) continue;
        const Piece *top = nullptr;
        for (const Piece &p : std::as_const(pieces))
            if (p.start <= cuts[i - 1] + 1e-6 && p.end >= cuts[i] - 1e-6 && (!top || p.track > top->track || (p.track == top->track && p.start > top->start))) top = &p;
        if (!top) continue;
        if (!parts.isEmpty() && parts.last().p == top && std::abs(parts.last().b - cuts[i - 1]) < 1e-6) parts.last().b = cuts[i];
        else parts << Part{cuts[i - 1], cuts[i], top};
    }

    struct At { double t; Spot s; bool jump; };
    QVector<At> way;
    for (const Part &q : std::as_const(parts)) {
        const double a = q.p->media(q.a), b = q.p->media(q.b);
        const QVector<Spot> s = spots(*q.p, a, b);
        double before = -1;
        for (qsizetype i = 0; i < s.size(); ++i) {
            if (s[i].t >= b - 1e-4 || (s[i].t < a - 1e-4 && (i + 1 >= s.size() || s[i + 1].t <= a + 1e-4 || a - s[i].t > 0.1))) continue;
            const double t = std::max(q.a, q.p->time(s[i].t));
            way << At{t, s[i], before < 0 || t - before > 0.5};
            before = t;
        }
    }
    if (way.isEmpty()) return no(S("The object is not tracked where the title is: track that part in Logging first."));

    // the picture on which the title stands where it was put
    const QVariant chosen = f.value(S("at"));                       // (undefined in JavaScript is there, but not valid)
    double at = chosen.isValid() && !chosen.isNull() ? chosen.toDouble() : -1;
    if (at < 0) {
        const Part *q = &parts.first();
        for (const Part &p : std::as_const(parts)) if (now >= p.a && now < p.b) q = &p;
        at = q->p->media(std::clamp(now, q->a, q->b - 1e-3));
    }
    const Piece *home = &pieces.first();
    const auto away = [&](const Piece &p) { return std::max({0.0, p.media(p.start) - at, at - p.media(p.end)}); };
    for (const Piece &p : std::as_const(pieces)) if (away(p) < away(*home) - 1e-6 || (away(p) < away(*home) + 1e-6 && p.track > home->track)) home = &p;
    QVector<Spot> near = spots(*home, at, at);
    if (near.isEmpty()) near = spots(*home, -1, 1e9);
    if (near.isEmpty()) near << way.first().s;
    const Spot zero = *std::min_element(near.begin(), near.end(), [&](const Spot &a, const Spot &b) { return std::abs(a.t - at) < std::abs(b.t - at); });

    const double full[] = {0, 0, w, h};
    double base[4];
    const bool unset = nowhere(params);
    for (int i = 0; i < 4; ++i) { const QVariant v = params.value(QLatin1String(kPlace[i])); base[i] = unset || !v.isValid() ? full[i] : valueAt(v, own); }
    const bool size = f.value(S("size")).toBool();
    QVector<Key> keys[4];
    const auto put = [&](double t, const Spot &s) {
        const double m = std::max(0.0, own + t - begin), z = size ? std::clamp(std::exp(s.big - zero.big), 0.1, 10.0) : 1;
        keys[0] << Key{m, s.x + z * (base[0] - zero.x)};
        keys[1] << Key{m, s.y + z * (base[1] - zero.y)};
        keys[2] << Key{m, z * base[2]};
        keys[3] << Key{m, z * base[3]};
    };
    for (qsizetype i = 0; i < way.size(); ++i) {
        if (i > 0 && way[i].jump && way[i].t - 0.001 > way[i - 1].t) put(way[i].t - 0.001, way[i - 1].s);     // it stays where it was last
        put(way[i].t, way[i].s);
    }
    QVariantMap out;
    for (int i = 0; i < 4; ++i) {
        if (!size && i > 1) { out.insert(QLatin1String(kPlace[i]), base[i]); continue; }
        QVariantList kf;
        for (const Key &k : thin(keys[i], 0.2)) kf << QVariantMap{{S("t"), std::round(k.t * 1e6) / 1e6}, {S("v"), std::round(k.v * 100) / 100}};
        out.insert(QLatin1String(kPlace[i]), QVariantMap{{S("kf"), kf}});
    }
    return {{S("params"), out}, {S("at"), zero.t}};
}

QVariantList ObjectLinks::turns(const QVariantList &effects, const QVariantMap &grade, const QString &node, const QVariantList &times, double w, double h) const
{
    const auto list = [](const PictureTurn::Matrix &m) { return QVariantList{m[0], m[1], m[2], m[3]}; };
    QVariantList out;
    for (const QVariant &t : times) {
        const PictureTurn::Around a = PictureTurn::ofNode(effects, grade, node, t.toDouble(), w, h);
        out << QVariantMap{{S("before"), list(a.before)}, {S("after"), list(PictureTurn::inverse(a.after))}};
    }
    return out;
}

QJsonObject ObjectLinks::resolvedGrade(const QJsonObject &grade)
{
    QJsonArray nodes = grade.value(S("nodes")).toArray();
    bool changed = false;
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        QJsonObject n = nodes[i].toObject(), p = n.value(S("params")).toObject(), m = p.value(S("objectMask")).toObject();
        const QString id = m.value(S("object")).toString();
        if (id.isEmpty()) continue;
        const QJsonObject o = s_links ? s_links->m_objects.value(id) : QJsonObject();
        m.insert(S("layers"), o.value(S("layers")).toArray());
        m.insert(S("fine"), o.value(S("fine")).toBool() && m.value(S("fine")).toBool(true));     // (switched off for the object: for all)
        p.insert(S("objectMask"), m);
        n.insert(S("params"), p);
        nodes[i] = n;
        changed = true;
    }
    if (!changed) return grade;
    QJsonObject out = grade;
    out.insert(S("nodes"), nodes);
    return out;
}

QString (*ObjectLinks::voice)(const QString &, const QString &, const QString &) = nullptr;

QVariantList ObjectLinks::resolved(const QVariantList &clips, double w, double h, const QString &projectDir)
{
    QVariantList out = clips;
    for (qsizetype i = 0; i < out.size(); ++i) {
        const QVariantMap c = clips[i].toMap();
        QVariantMap to;
        if (const QVariantList inner = c.value(S("nestedClips")).toList(); !inner.isEmpty()) to.insert(S("nestedClips"), resolved(inner, w, h, projectDir));
        // (looked at only when there is something to do: a list may have thousands of clips)
        const QString text = c.value(S("effects")).toString();
        if (text.contains(QLatin1String("\"objectMask\"")) || text.contains(QLatin1String("\"follow\""))) {
            QJsonArray list = QJsonDocument::fromJson(text.toUtf8()).array();
            const bool title = c.value(S("clipKind")).toString() == QLatin1String("title");
            for (qsizetype k = 0; k < list.size(); ++k) {
                QJsonObject e = list[k].toObject();
                const QString type = e.value(S("type")).toString();
                if (type == QLatin1String("grade")) e = resolvedGrade(e);
                else if (const QJsonObject f = e.value(S("follow")).toObject(); title && s_links && type == QLatin1String("transform") && (f.contains(S("object")) || f.contains(S("track")))) {
                    const QVariantList under = c.contains(S("under")) ? c.value(S("under")).toList() : clips;
                    const QVariantMap r = s_links->follow(c, under, f.toVariantMap(), e.value(S("params")).toObject().toVariantMap(), 0, w, h, projectDir);
                    if (r.contains(S("params"))) {
                        e.insert(S("params"), QJsonObject::fromVariantMap(r.value(S("params")).toMap()));
                        e.remove(S("follow"));                  // done: an engine may send its list through here again
                    }
                }
                list[k] = e;
            }
            to.insert(S("effects"), QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact)));
        }
        if (voice && text.contains(QLatin1String("\"cleanvoice\"")))
            to.insert(S("effects"), voice(to.value(S("effects"), text).toString(), c.value(S("itemPath")).toString(), projectDir));
        if (to.isEmpty() && !c.contains(S("under"))) continue;
        QVariantMap n = c;
        n.remove(S("under"));
        for (auto it = to.cbegin(); it != to.cend(); ++it) n.insert(it.key(), it.value());
        out[i] = n;
    }
    return TrackBetween::expanded(out);
}
