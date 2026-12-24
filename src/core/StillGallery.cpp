#include "StillGallery.h"
#include "TimelineEngine.h"

#include <QCache>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
#include <QJsonArray>
#include <QPainter>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThreadPool>
#include <QUuid>
#include <QWaitCondition>

#include <algorithm>
#include <array>
#include <cmath>

struct StillGallery::Store {
    QMutex mutex;
    QWaitCondition written;
    int writing = 0;
    QHash<QString, QString> files;           // id -> absolute path
    QHash<QString, QImage> pending;          // not on disk yet
    QCache<QString, QImage> full{4};         // a few whole pictures
    QHash<QString, QImage> thumbs;           // id/WxH

    QImage picture(const QString &id)
    {
        QString file;
        {
            QMutexLocker l(&mutex);
            if (pending.contains(id)) return pending.value(id);
            if (QImage *i = full.object(id)) return *i;
            file = files.value(id);
        }
        if (file.isEmpty()) return {};
        QImage img(file);
        if (img.isNull()) return {};
        img = img.convertToFormat(QImage::Format_RGBA8888);
        QMutexLocker l(&mutex);
        if (files.value(id) == file) full.insert(id, new QImage(img));
        return img;
    }
};

namespace {

QImage fitted(const QImage &img, const QSize &box)
{
    if (img.isNull() || box.isEmpty()) return {};
    return img.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

class StillProvider : public QQuickImageProvider {
public:
    explicit StillProvider(std::shared_ptr<StillGallery::Store> s)
        : QQuickImageProvider(QQuickImageProvider::Image, QQmlImageProviderBase::ForceAsynchronousImageLoading), m_store(std::move(s)) {}
    QImage requestImage(const QString &idRev, QSize *size, const QSize &want) override
    {
        const QString id = idRev.section(QLatin1Char('/'), 0, 0);
        const bool small = want.width() > 0 || want.height() > 0;
        const QString key = QStringLiteral("%1/%2x%3").arg(id).arg(want.width()).arg(want.height());
        if (small) {
            QMutexLocker l(&m_store->mutex);
            if (m_store->thumbs.contains(key)) {
                const QImage t = m_store->thumbs.value(key);
                if (size) *size = t.size();
                return t;
            }
        }
        QImage img = m_store->picture(id);
        if (small && !img.isNull()) {
            img = fitted(img, QSize(want.width() > 0 ? want.width() : 100000, want.height() > 0 ? want.height() : 100000));
            QMutexLocker l(&m_store->mutex);
            if (m_store->files.contains(id)) m_store->thumbs.insert(key, img);
        }
        if (size) *size = img.size();
        return img;
    }
private:
    std::shared_ptr<StillGallery::Store> m_store;
};

double round1(double v) { return std::round(v * 10.0) / 10.0; }

} // namespace

StillGallery::StillGallery(QObject *parent) : QObject(parent), m_store(std::make_shared<Store>()) {}
StillGallery::~StillGallery() { waitForFiles(); }

QQuickImageProvider *StillGallery::createProvider() { return new StillProvider(m_store); }

TimelineEngine *StillGallery::engine() const { return qobject_cast<TimelineEngine *>(m_engine.data()); }
void StillGallery::setEngine(TimelineEngine *e)
{
    if (m_engine == e) return;
    m_engine = e;
    emit engineChanged();
}

int StillGallery::indexOf(const QString &id) const
{
    for (int i = 0; i < m_items.size(); ++i)
        if (m_items.at(i).value(QLatin1String("id")).toString() == id) return i;
    return -1;
}

void StillGallery::touch()
{
    ++m_revision;
    emit changed();
}

QStringList StillGallery::ids() const
{
    QStringList out;
    for (const QJsonObject &o : m_items) out << o.value(QLatin1String("id")).toString();
    return out;
}

QJsonObject StillGallery::entry(const QString &id) const
{
    const int i = indexOf(id);
    return i < 0 ? QJsonObject() : m_items.at(i);
}

QVariant StillGallery::grade(const QString &id) const
{
    const QJsonValue g = entry(id).value(QLatin1String("grade"));
    return g.isObject() ? QVariant(g.toObject().toVariantMap()) : QVariant::fromValue(nullptr);
}

QVariantList StillGallery::stills() const
{
    QVariantList out;
    QMutexLocker l(&m_store->mutex);
    for (QJsonObject o : m_items) {
        const QString id = o.value(QLatin1String("id")).toString();
        o.insert(QStringLiteral("hasGrade"), o.value(QLatin1String("grade")).isObject());
        o.remove(QStringLiteral("grade"));
        o.insert(QStringLiteral("missing"), !m_store->pending.contains(id) && !QFile::exists(m_store->files.value(id)));
        out << o.toVariantMap();
    }
    return out;
}

// ---------------------------------------------------------------- project
void StillGallery::open(const QString &projectDir, const QVariant &gallery)
{
    waitForFiles();
    m_items.clear();
    m_deleted.clear();
    m_nextId = 1;
    m_dir = projectDir;
    static const QRegularExpression number(QStringLiteral("^st(\\d+)$"));
    const QJsonObject g = QJsonObject::fromVariantMap(gallery.toMap());
    {
        QMutexLocker l(&m_store->mutex);
        m_store->files.clear();
        m_store->pending.clear();
        m_store->full.clear();
        m_store->thumbs.clear();
        for (const QJsonValue &v : g.value(QLatin1String("stills")).toArray()) {
            const QJsonObject o = v.toObject();
            const QString id = o.value(QLatin1String("id")).toString();
            const QString file = QDir::cleanPath(o.value(QLatin1String("file")).toString());
            const auto m = number.match(id);
            if (!m.hasMatch() || m_store->files.contains(id)) continue;
            // only ever below the project's own stills folder
            if (!file.startsWith(QLatin1String("stills/"))) continue;
            m_nextId = std::max(m_nextId, m.captured(1).toInt() + 1);
            m_items << o;
            m_store->files.insert(id, m_dir + QLatin1Char('/') + file);
        }
    }
    m_nextId = std::max(m_nextId, g.value(QLatin1String("nextId")).toInt());
    setCompareId(QString());
    touch();
}

QVariantMap StillGallery::toJson() const
{
    if (m_items.isEmpty()) return {};
    QJsonArray a;
    for (const QJsonObject &o : m_items) a.append(o);
    return QJsonObject{{QStringLiteral("nextId"), m_nextId}, {QStringLiteral("stills"), a}}.toVariantMap();
}

bool StillGallery::copyTo(const QString &newProjectDir)
{
    waitForFiles();
    bool ok = true;
    if (newProjectDir != m_dir) {
        QMutexLocker l(&m_store->mutex);
        for (const QJsonObject &o : m_items) {
            const QString id = o.value(QLatin1String("id")).toString();
            const QString from = m_store->files.value(id);
            const QString to = newProjectDir + QLatin1Char('/') + o.value(QLatin1String("file")).toString();
            m_store->files.insert(id, to);
            if (QFile::exists(to)) continue;
            if (!QDir().mkpath(QFileInfo(to).path()) || !QFile::copy(from, to)) {
                qWarning() << "Gallery: could not copy" << from << "->" << to;
                ok = false;
            }
        }
        m_deleted.clear();                    // those stay with the old project
        m_dir = newProjectDir;
    }
    touch();
    return ok;
}

void StillGallery::projectSaved()
{
    waitForFiles();
    if (m_deleted.isEmpty()) return;
    // another project file of the folder (or the .bak) may still show it
    QByteArray others;
    const QDir dir(m_dir);
    for (const QString &f : dir.entryList({QStringLiteral("*.gpucs*")}, QDir::Files | QDir::Hidden)) {
        QFile file(dir.filePath(f));
        if (!file.open(QIODevice::ReadOnly)) return;     // cannot tell: keep them all
        others += file.readAll();
    }
    QStringList keep;
    for (const QString &rel : std::as_const(m_deleted)) {
        if (others.contains(QFileInfo(rel).fileName().toUtf8())) keep << rel;
        else QFile::remove(dir.filePath(rel));
    }
    m_deleted = keep;
}

// ---------------------------------------------------------------- stills
QVariantMap StillGallery::take(const QVariantMap &info)
{
    QImage img;
    QString why;
    TimelineEngine *e = engine();
    if (!e || !e->copyLastCanvasFrame(&img, nullptr, &why))
        return {{QStringLiteral("ok"), false}, {QStringLiteral("message"), QStringLiteral("There is no picture in the monitor yet.")}};
    const QString id = add(img, info);
    if (id.isEmpty()) return {{QStringLiteral("ok"), false}, {QStringLiteral("message"), QStringLiteral("The still could not be saved.")}};
    return {{QStringLiteral("ok"), true}, {QStringLiteral("id"), id}};
}

QString StillGallery::add(const QImage &rgba, const QVariantMap &info)
{
    if (rgba.isNull() || m_dir.isEmpty()) return {};
    const int n = m_nextId++;
    const QString id = QStringLiteral("st%1").arg(n);
    const QString rel = QStringLiteral("stills/%1/%2.png").arg(n / 1000, 3, 10, QLatin1Char('0'))
                            .arg(QUuid::createUuid().toString(QUuid::Id128).left(16));
    const QString file = m_dir + QLatin1Char('/') + rel;
    // the preview canvas is opaque
    const QImage img = rgba.convertToFormat(QImage::Format_RGBX8888).convertToFormat(QImage::Format_RGBA8888);
    QString name = info.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty())
        name = (info.value(QStringLiteral("clipName")).toString() + QLatin1Char(' ') + info.value(QStringLiteral("timecode")).toString()).trimmed();
    if (name.isEmpty()) name = QStringLiteral("Still %1").arg(n);
    QJsonObject o{{QStringLiteral("id"), id}, {QStringLiteral("name"), name}, {QStringLiteral("file"), rel},
                  {QStringLiteral("clipName"), info.value(QStringLiteral("clipName")).toString()},
                  {QStringLiteral("timeline"), info.value(QStringLiteral("timeline")).toString()},
                  {QStringLiteral("timecode"), info.value(QStringLiteral("timecode")).toString()},
                  {QStringLiteral("width"), img.width()}, {QStringLiteral("height"), img.height()},
                  {QStringLiteral("created"), QDateTime::currentDateTime().toString(Qt::ISODate)}};
    const QJsonValue g = QJsonValue::fromVariant(info.value(QStringLiteral("grade")));
    o.insert(QStringLiteral("grade"), g.isObject() && !g.toObject().isEmpty() ? g : QJsonValue(QJsonValue::Null));
    m_items << o;
    {
        QMutexLocker l(&m_store->mutex);
        m_store->files.insert(id, file);
        m_store->pending.insert(id, img);
        ++m_store->writing;
    }
    auto store = m_store;
    QPointer<StillGallery> self(this);
    QThreadPool::globalInstance()->start([store, self, id, file, img] {
        bool ok = QDir().mkpath(QFileInfo(file).path());
        if (ok) {
            QSaveFile f(file);
            ok = f.open(QIODevice::WriteOnly);
            if (ok) {
                QImageWriter w(&f, "png");
                w.setCompression(20);         // fast; the size hardly differs on camera pictures
                ok = w.write(img.convertToFormat(QImage::Format_RGB888)) && f.commit();
            }
        }
        {
            QMutexLocker l(&store->mutex);
            if (ok) store->pending.remove(id);   // failed: at least visible until the project closes
            --store->writing;
            store->written.wakeAll();
        }
        if (!ok) {
            qWarning() << "Gallery: could not write" << file;
            if (StillGallery *o = self.data())
                QMetaObject::invokeMethod(o, [self, file] {
                    if (self) emit self->failed(QStringLiteral("The still could not be written: %1").arg(file));
                }, Qt::QueuedConnection);
        }
    });
    touch();
    return id;
}

void StillGallery::waitForFiles() const
{
    QMutexLocker l(&m_store->mutex);
    while (m_store->writing > 0) m_store->written.wait(&m_store->mutex);
}

bool StillGallery::rename(const QString &id, const QString &name)
{
    const int i = indexOf(id);
    const QString n = name.trimmed();
    if (i < 0 || n.isEmpty()) return false;
    if (m_items.at(i).value(QLatin1String("name")).toString() == n) return true;
    m_items[i].insert(QStringLiteral("name"), n);
    touch();
    return true;
}

bool StillGallery::remove(const QString &id)
{
    const int i = indexOf(id);
    if (i < 0) return false;
    waitForFiles();
    m_deleted << m_items.at(i).value(QLatin1String("file")).toString();
    m_items.removeAt(i);
    {
        QMutexLocker l(&m_store->mutex);
        m_store->files.remove(id);
        m_store->pending.remove(id);
        m_store->full.remove(id);
        for (auto it = m_store->thumbs.begin(); it != m_store->thumbs.end();)
            it = it.key().startsWith(id + QLatin1Char('/')) ? m_store->thumbs.erase(it) : std::next(it);
    }
    if (m_compareId == id) setCompareId(QString());
    touch();
    return true;
}

QImage StillGallery::image(const QString &id) const { return m_store->picture(id); }

// ---------------------------------------------------------------- compare
void StillGallery::setCompareId(const QString &id)
{
    const QString v = indexOf(id) >= 0 ? id : QString();
    if (v == m_compareId) return;
    m_compareId = v;
    emit compareChanged();
}

void StillGallery::setSplit(double s)
{
    s = std::isfinite(s) ? std::clamp(s, 0.0, 1.0) : 0.5;
    if (s == m_split) return;
    m_split = s;
    emit compareChanged();
}

void StillGallery::setVertical(bool v)
{
    if (v == m_vertical) return;
    m_vertical = v;
    emit compareChanged();
}

std::function<QImage(const QImage &)> StillGallery::overlay() const
{
    if (m_compareId.isEmpty()) return {};
    return [store = m_store, id = m_compareId, split = m_split, vertical = m_vertical](const QImage &frame) {
        return splitPicture(frame, store->picture(id), split, vertical);
    };
}

QImage StillGallery::splitPicture(const QImage &frame, const QImage &still, double split, bool vertical)
{
    if (frame.isNull() || still.isNull()) return frame;
    const int w = frame.width(), h = frame.height();
    const QRect part = vertical ? QRect(0, 0, int(std::lround(w * split)), h) : QRect(0, 0, w, int(std::lround(h * split)));
    if (part.isEmpty()) return frame;
    // nearest: the scopes measure real pixel values of the still
    const QImage s = still.size() == frame.size() ? still : still.scaled(frame.size(), Qt::KeepAspectRatio, Qt::FastTransformation);
    QImage out = frame.convertToFormat(QImage::Format_RGBA8888);
    QPainter p(&out);
    p.setCompositionMode(QPainter::CompositionMode_Source);
    p.setClipRect(part);
    p.fillRect(part, Qt::black);
    p.drawImage((w - s.width()) / 2, (h - s.height()) / 2, s);
    p.end();
    return out;
}

QImage StillGallery::sideBySide(const QImage &still, const QImage &current, int maxDim)
{
    const auto fit = [maxDim](const QImage &i) {
        return std::max(i.width(), i.height()) <= maxDim ? i : fitted(i, QSize(maxDim, maxDim));
    };
    const QImage a = fit(still);
    if (a.isNull() || current.isNull()) return {};
    // the same height, whatever the two were taken at (preview scale)
    const QImage b = current.scaled(QSize(100000, a.height()), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    constexpr int gap = 8;
    QImage out(a.width() + gap + b.width(), a.height(), QImage::Format_RGB888);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, a);
    p.drawImage(a.width() + gap, 0, b);
    p.end();
    return out;
}

QJsonObject StillGallery::levels(const QImage &rgba, const QRectF &region)
{
    if (rgba.isNull()) return {};
    const QImage img = rgba.format() == QImage::Format_RGBA8888 ? rgba : rgba.convertToFormat(QImage::Format_RGBA8888);
    const int x0 = std::clamp(int(std::floor(region.left() * img.width())), 0, img.width() - 1);
    const int y0 = std::clamp(int(std::floor(region.top() * img.height())), 0, img.height() - 1);
    const int x1 = std::clamp(int(std::ceil(region.right() * img.width())), x0 + 1, img.width());
    const int y1 = std::clamp(int(std::ceil(region.bottom() * img.height())), y0 + 1, img.height());
    std::array<std::array<qint64, 256>, 4> hist{};
    double sat = 0;
    qint64 n = 0;
    for (int y = y0; y < y1; ++y) {
        const uchar *p = img.constScanLine(y) + x0 * 4;
        for (int x = x0; x < x1; ++x, p += 4) {
            const int r = p[0], g = p[1], b = p[2];
            ++hist[0][r]; ++hist[1][g]; ++hist[2][b];
            ++hist[3][int(0.2126 * r + 0.7152 * g + 0.0722 * b + 0.5)];      // Rec.709
            sat += std::max({r, g, b}) - std::min({r, g, b});
            ++n;
        }
    }
    QJsonObject out;
    double mean[4];
    static const char *const names[4] = {"red", "green", "blue", "luma"};
    for (int c = 0; c < 4; ++c) {
        double sum = 0;
        for (int v = 0; v < 256; ++v) sum += double(v) * hist[c][v];
        const auto percentile = [&](double q) {
            qint64 seen = 0;
            for (int v = 0; v < 256; ++v) {
                seen += hist[c][v];
                if (seen > 0 && seen >= q * n) return v / 2.55;
            }
            return 100.0;
        };
        mean[c] = sum / n / 2.55;
        out.insert(QLatin1String(names[c]), QJsonObject{{QStringLiteral("black"), round1(percentile(0.01))},
                                                       {QStringLiteral("mid"), round1(percentile(0.5))},
                                                       {QStringLiteral("white"), round1(percentile(0.99))},
                                                       {QStringLiteral("mean"), round1(mean[c])}});
    }
    out.insert(QStringLiteral("saturation"), round1(sat / n / 2.55));
    out.insert(QStringLiteral("warmth"), round1(mean[0] - mean[2]));
    return out;
}

QJsonObject StillGallery::difference(const QJsonObject &still, const QJsonObject &current)
{
    QJsonObject out;
    for (auto it = current.begin(); it != current.end(); ++it) {
        if (it.value().isObject()) out.insert(it.key(), difference(still.value(it.key()).toObject(), it.value().toObject()));
        else out.insert(it.key(), round1(it.value().toDouble() - still.value(it.key()).toDouble()));
    }
    return out;
}
