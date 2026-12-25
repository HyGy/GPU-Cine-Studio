#include "BinFrames.h"
#include "FrameEncode.h"
#include "TimeArgs.h"
#include "TimeFmt.h"
#include "TimelineQueries.h"
#include "ToolRegistry.h"
#include "core/BackendManager.h"
#include "core/ClipBuilder.h"
#include "core/MediaFrames.h"
#include "core/ProjectBinModel.h"
#include "core/edit/EditCommands.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QPainter>
#include <QQmlEngine>
#include <QThread>

#include <cmath>
#include <memory>

using namespace McpTime;

namespace {

constexpr qint64 kMaxInlineBytes = 8 * 1024 * 1024;     // as preview_frame

QString S(const char *s) { return QString::fromLatin1(s); }

QJsonObject err(const QString &code, const QString &message, const QJsonObject &details = {})
{
    return EditCommands::error(code, message, details);
}

// One picture to take; the worker fills in the second half.
struct Shot {
    QString itemId, name, file;
    double time = -1;            // < 0: `part` of the length
    double part = 0;
    QString problem;             // known before anything is opened
    // ---
    QImage image;                // scaled down
    QSize source;
    double length = 0;
    bool still = false, clamped = false;
    QString decoder;
};

QImage opaque(const QImage &img)
{
    QImage out(img.size(), QImage::Format_RGB32);
    out.fill(Qt::black);
    QPainter(&out).drawImage(0, 0, img);
    return out;
}

// All shots of one file; again in software when the device cannot.
void take(QList<Shot *> shots, const QStringList &hw, int maxDim, double fps, const std::function<bool()> &stopped)
{
    const QString file = shots.first()->file;
    for (const QStringList &elements : hw.isEmpty() ? QList<QStringList>{{}} : QList<QStringList>{hw, {}}) {
        MediaFrames::Reader reader(file, elements, stopped);
        QImage stillImage;
        bool all = reader.ok();
        for (Shot *s : shots) {
            s->problem = reader.error();
            if (!reader.ok()) break;
            s->length = reader.duration();
            s->still = s->length <= 0;
            if (s->time < 0) s->time = std::floor(s->part * s->length * fps + 1e-6) / fps;
            QImage img = s->still && !stillImage.isNull() ? stillImage : reader.at(s->time, &s->clamped);
            if (s->still) stillImage = img;
            s->problem = img.isNull() ? (reader.error().isEmpty() ? S("no picture") : reader.error()) : QString();
            if (img.isNull()) { all = false; break; }
            s->source = img.size();
            s->image = opaque(img.scaled(FrameEncode::fitSize(img.size(), maxDim), Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
            s->decoder = reader.decoders();
        }
        if (all || stopped()) return;
        if (!elements.isEmpty())
            qInfo().noquote() << "get_bin_frames:" << QFileInfo(file).fileName() << "cannot be decoded on the device ("
                              << shots.first()->problem << "), in software now";
    }
}

struct Sheet {
    QImage image;
    int columns = 1, rows = 1;
};

// Tiles in reading order, the label under each picture; the longest side fits maxDim.
Sheet contactSheet(const QList<Shot> &shots, const QStringList &labels, int maxDim, bool sameShape)
{
    const int n = int(shots.size());
    double aspect = 16.0 / 9.0;
    int widest = 1;
    for (const Shot &s : shots) {
        if (sameShape && !s.source.isEmpty()) aspect = double(s.source.width()) / s.source.height();
        widest = std::max(widest, s.source.isEmpty() ? 160 : s.source.width());
    }
    const auto strip = [](int w) { return std::clamp(w / 14, 15, 40); };
    const int gap = 4;
    int cols = 1, tileW = 0;
    for (int c = 1; c <= n; ++c) {
        const int r = (n + c - 1) / c;
        int w = std::min((maxDim - gap * (c - 1)) / c, widest);
        while (w > 8 && r * (int(w / aspect) + strip(w)) + gap * (r - 1) > maxDim) --w;
        if (w >= tileW) { tileW = w; cols = c; }
    }
    tileW = std::max(tileW, 16);
    const int tileH = std::max(1, int(std::lround(tileW / aspect))), label = strip(tileW);
    Sheet out;
    out.columns = cols;
    out.rows = (n + cols - 1) / cols;
    out.image = QImage(cols * tileW + gap * (cols - 1), out.rows * (tileH + label) + gap * (out.rows - 1), QImage::Format_RGB32);
    out.image.fill(QColor(24, 24, 24));
    QPainter p(&out.image);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    QFont font;
    font.setPixelSize(std::max(10, label - 5));
    p.setFont(font);
    for (int i = 0; i < n; ++i) {
        const QRect tile((i % cols) * (tileW + gap), (i / cols) * (tileH + label + gap), tileW, tileH);
        const Shot &s = shots.at(i);
        if (s.image.isNull()) {
            p.fillRect(tile, QColor(70, 70, 70));
            p.setPen(QColor(230, 230, 230));
            p.drawText(tile.adjusted(4, 4, -4, -4), Qt::AlignCenter | Qt::TextWordWrap, s.problem);
        } else {
            QRect at(QPoint(), s.image.size().scaled(tile.size(), Qt::KeepAspectRatio));
            at.moveCenter(tile.center());
            if (sameShape) at = tile;
            p.fillRect(tile, Qt::black);
            p.drawImage(at, s.image.scaled(at.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
        }
        p.setPen(Qt::white);
        const QRect text(tile.left() + 2, tile.bottom() + 1, tileW - 4, label);
        p.drawText(text, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(labels.at(i), Qt::ElideMiddle, text.width()));
    }
    return out;
}

} // namespace

BinFrames::BinFrames(TimelineQueries *queries, QQmlEngine *engine, QObject *parent)
    : QObject(parent), m_queries(queries), m_engine(engine)
{
    m_pool.setMaxThreadCount(1);
    m_pool.setThreadPriority(QThread::LowPriority);
}

BinFrames::~BinFrames()
{
    m_quit = true;
    m_pool.waitForDone();
}

BackendManager *BinFrames::backend() const
{
    const int id = qmlTypeId("VideoEditor", 1, 0, "Backend");
    return m_engine && id >= 0 ? m_engine->singletonInstance<BackendManager *>(id) : nullptr;
}

void BinFrames::registerTools(ToolRegistry *registry)
{
    registry->registerAsyncTool(ToolRegistry::loadSpec(S("get_bin_frames")), ToolRegistry::Mode::Read,
                                [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) { frames(a, c, std::move(done)); });
}

void BinFrames::frames(const QJsonObject &a, const CallContext &ctx, Done done)
{
    if (const QJsonObject g = m_queries->guard(); !g.isEmpty()) { done(g); return; }
    BackendManager *b = backend();
    if (!b) { done(err(S("engine_error"), S("Project bin not available."))); return; }
    ProjectBinModel *bin = b->projectBinModel();
    const bool one = a.contains(S("binItemId")), list = a.contains(S("binItemIds")), folder = a.contains(S("folderId"));
    if (int(one) + int(list) + int(folder) != 1) { done(invalidArg(S("Give exactly one of binItemId, binItemIds or folderId."))); return; }
    if (!one && (a.contains(S("times")) || a.contains(S("count")))) {
        done(invalidArg(S("times and count are for one binItemId; several items give one picture each, from their middle.")));
        return;
    }
    if (a.contains(S("times")) && a.contains(S("count"))) { done(invalidArg(S("Give only one of times and count."))); return; }
    const double fps = ToolRegistry::projectFps();

    // Why an item has no picture ("" = it has one).
    const auto refuse = [bin](const QModelIndex &ix) -> QString {
        if (!ix.isValid() || bin->data(ix, ProjectBinModel::PseudoRole).toBool()) return S("no such bin item (list_bin_items shows the ids)");
        if (bin->data(ix, ProjectBinModel::SyntheticRole).toBool()) return S("a clip of a timeline, not a file (preview_frame shows the timeline)");
        if (bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) return S("a folder (give it as folderId)");
        const QString type = bin->data(ix, ProjectBinModel::TypeRole).toString();
        if (type == S("title")) return S("a title, not a file (put it on a timeline and use preview_frame)");
        if (type == S("timeline")) return S("a timeline, not a file (switch_timeline and preview_frame show it)");
        if (type != S("image") && !bin->data(ix, ProjectBinModel::VideoRole).toBool()) return S("only sound, no picture (analyze_audio measures it)");
        const QString file = ClipBuilder::localPath(bin->data(ix, ProjectBinModel::PathRole).toString());
        if (!QFileInfo::exists(file)) return S("the file is missing on disk: ") + file;
        return {};
    };
    const auto shotOf = [&](const QString &id, const QModelIndex &ix) {
        Shot s;
        s.itemId = id;
        s.name = bin->data(ix, ProjectBinModel::NameRole).toString();
        s.file = ClipBuilder::localPath(bin->data(ix, ProjectBinModel::PathRole).toString());
        s.problem = refuse(ix);
        s.part = 0.5;
        return s;
    };

    QList<Shot> shots;
    int total = 0, noPicture = 0;
    const int offset = a.value(S("offset")).toInt(0), limit = a.value(S("limit")).toInt(12);
    if (one) {
        const QString id = a.value(S("binItemId")).toString();
        const QModelIndex ix = bin->indexFromItemId(id);
        const Shot base = shotOf(id, ix);
        if (!base.problem.isEmpty()) {
            done(err(ix.isValid() ? S("invalid_argument") : S("not_found"), QStringLiteral("Bin item %1: %2.").arg(id, base.problem)));
            return;
        }
        const QJsonArray times = a.value(S("times")).toArray();
        for (const QJsonValue &v : times) {
            TimeArg t;
            const QJsonObject e = resolveTime(v.toObject(), S("time"), fps, &t);
            if (!e.isEmpty()) { done(e); return; }
            if (!t.given) { done(invalidArg(S("Every entry of times needs one of time_s, time_tc or time_frame."))); return; }
            Shot s = base;
            s.time = t.seconds;
            shots << s;
        }
        // a still picture is the same at any time
        const bool still = bin->data(ix, ProjectBinModel::TypeRole).toString() == S("image");
        const int count = !times.isEmpty() ? 0 : still ? 1 : a.value(S("count")).toInt(6);
        for (int i = 0; i < count; ++i) {
            Shot s = base;
            s.part = (i + 0.5) / count;
            shots << s;
        }
        total = int(shots.size());
    } else {
        QList<Shot> all;
        if (list) {
            for (const QJsonValue &v : a.value(S("binItemIds")).toArray()) all << shotOf(v.toString(), bin->indexFromItemId(v.toString()));
        } else {
            const QString id = a.value(S("folderId")).toString();
            const bool deep = a.value(S("recursive")).toBool(true);
            QModelIndex start;
            if (id != S("root")) {
                start = bin->indexFromItemId(id);
                if (!start.isValid()) { done(err(S("not_found"), S("No bin item ") + id)); return; }
                if (!bin->data(start, ProjectBinModel::IsFolderRole).toBool()) { done(invalidArg(id + S(" is not a folder."))); return; }
            }
            std::function<void(const QModelIndex &)> walk = [&](const QModelIndex &parent) {
                for (int r = 0; r < bin->rowCount(parent); ++r) {
                    const QModelIndex ix = bin->index(r, 0, parent);
                    if (bin->data(ix, ProjectBinModel::SyntheticRole).toBool()) continue;
                    if (bin->data(ix, ProjectBinModel::PseudoRole).toBool()) { walk(ix); continue; }
                    if (bin->data(ix, ProjectBinModel::IsFolderRole).toBool()) { if (deep) walk(ix); continue; }
                    const QString type = bin->data(ix, ProjectBinModel::TypeRole).toString();
                    if (type == S("image") || (type == S("video") && bin->data(ix, ProjectBinModel::VideoRole).toBool()))
                        all << shotOf(bin->data(ix, ProjectBinModel::IdRole).toString(), ix);
                    else
                        ++noPicture;
                }
            };
            walk(start);
        }
        total = int(all.size());
        shots = all.mid(offset, limit);
        if (shots.isEmpty()) {
            done(total ? invalidArg(QStringLiteral("offset %1 is behind the last of %2 items.").arg(offset).arg(total))
                       : invalidArg(S("The folder has no item with a picture.")));
            return;
        }
    }

    const bool sheet = a.value(S("layout")).toString(S("sheet")) == S("sheet");
    const int maxDim = a.value(S("maxDimension")).toInt(sheet ? 1280 : 768), quality = a.value(S("quality")).toInt(85);
    const QString format = a.value(S("format")).toString(S("jpeg"));
    // decided here (GUI thread); empty = software
    const QStringList hw = b->thumbnailDecodeEffective() == S("cpu") ? QStringList() : b->thumbnailDecodeElements();
    const auto cancelled = ctx.cancelled;
    const auto progress = ctx.progress;

    m_pool.start([=, this]() mutable {
        QElapsedTimer clock;
        clock.start();
        const auto stopped = [this, cancelled] { return m_quit || (cancelled && cancelled->load()); };
        const auto answer = [this, done](const QJsonObject &o) { QMetaObject::invokeMethod(this, [done, o] { done(o); }, Qt::QueuedConnection); };
        QList<QList<Shot *>> files;
        if (one) {
            QList<Shot *> f;
            for (Shot &s : shots) f << &s;
            files << f;
        } else {
            for (Shot &s : shots)
                if (s.problem.isEmpty()) files << QList<Shot *>{&s};
        }
        for (int i = 0; i < files.size() && !stopped(); ++i) {
            if (progress && i) {
                const double p = double(i) / files.size();
                QMetaObject::invokeMethod(this, [progress, p] { progress(p, S("Reading pictures")); }, Qt::QueuedConnection);
            }
            take(files.at(i), hw, maxDim, fps, stopped);
        }
        if (stopped()) { answer(err(S("cancelled"), S("The call was cancelled."))); return; }

        QJsonArray pictures, content;
        QStringList labels;
        qint64 bytes = 0;
        const Shot *bad = nullptr;
        const auto encode = [&](const QImage &img) {
            const FrameEncode::Result r = FrameEncode::encode(img, maxDim, format, quality);
            bytes += r.bytes.size();
            content.append(QJsonObject{{S("type"), S("image")}, {S("data"), QString::fromLatin1(r.bytes.toBase64())}, {S("mimeType"), r.mimeType}});
            return r;
        };
        for (const Shot &s : shots) {
            QJsonObject o;
            QString label = one ? QString() : s.name;
            if (!one) {
                o.insert(S("binItemId"), s.itemId);
                o.insert(S("name"), s.name);
            }
            if (s.image.isNull()) {
                if (!bad) bad = &s;
                o.insert(S("error"), s.problem);
            } else {
                o.insert(S("sourceWidth"), s.source.width());
                o.insert(S("sourceHeight"), s.source.height());
                if (!s.still) {
                    const double t = s.clamped ? std::max(0.0, std::ceil(s.length * fps - 1e-6) - 1) / fps : s.time;
                    o.insert(S("time_s"), TimeFmt::round6(t));
                    o.insert(S("time_tc"), TimeFmt::timecode(t, fps));
                    o.insert(S("time_frame"), double(TimeFmt::frameOf(t, fps)));
                    if (s.clamped) o.insert(S("clamped"), true);
                    label += (label.isEmpty() ? QString() : S("  ")) + TimeFmt::timecode(t, fps);
                    if (one) label += QStringLiteral("  (%1 s)").arg(t, 0, 'f', 2);
                }
                if (!sheet) {
                    const FrameEncode::Result r = encode(s.image);
                    o.insert(S("image"), int(content.size()) - 1);
                    o.insert(S("width"), r.width);
                    o.insert(S("height"), r.height);
                }
            }
            labels << (label.isEmpty() ? s.name : label);
            pictures.append(o);
        }
        if (one && bad) {
            answer(err(S("engine_error"), QStringLiteral("%1 could not be read: %2.").arg(bad->name, bad->problem)));
            return;
        }
        QJsonObject out{{S("ok"), true}, {S("layout"), sheet ? S("sheet") : S("separate")}, {S("format"), format}, {S("fps"), fps},
                        {S("fpsText"), fpsText(fps)}, {S("pictures"), pictures}, {S("time_ms"), double(clock.elapsed())}};
        for (const Shot &s : shots)
            if (!s.decoder.isEmpty()) { out.insert(S("decoder"), s.decoder); break; }
        if (one) {
            out.insert(S("binItemId"), shots.first().itemId);
            out.insert(S("name"), shots.first().name);
            if (shots.first().length > 0) out.insert(S("duration_s"), TimeFmt::round6(shots.first().length));
        } else {
            const int next = offset + int(shots.size());
            out.insert(S("total"), total);
            out.insert(S("offset"), offset);
            out.insert(S("nextOffset"), next < total ? QJsonValue(next) : QJsonValue(QJsonValue::Null));
            if (folder) out.insert(S("withoutPicture"), noPicture);
        }
        if (sheet) {
            const Sheet sh = contactSheet(shots, labels, maxDim, one);
            const FrameEncode::Result r = encode(sh.image);
            out.insert(S("sheet"), QJsonObject{{S("columns"), sh.columns}, {S("rows"), sh.rows}, {S("width"), r.width}, {S("height"), r.height}});
        }
        if (bytes > kMaxInlineBytes) {
            answer(err(S("too_large"), QStringLiteral("The images are %1 MiB together (limit 8 MiB). Ask for format jpeg, a smaller "
                                                      "maxDimension or fewer pictures.").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1)));
            return;
        }
        out.insert(S("_content"), content);
        answer(out);
    });
}
