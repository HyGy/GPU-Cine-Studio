#include "AudioTools.h"
#include "TimeArgs.h"
#include "TimeFmt.h"
#include "TimelineQueries.h"
#include "ToolRegistry.h"
#include "core/BackendManager.h"
#include "core/ClipBuilder.h"
#include "core/GlTimeline.h"
#include "core/LocalPath.h"
#include "core/NestedSource.h"
#include "core/ProjectBinModel.h"
#include "core/ProjectSettings.h"
#include "core/edit/EditCommands.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <QJSValue>
#include <QJsonDocument>
#include <QQmlEngine>
#include <QSaveFile>
#include <QUrl>

#include <gst/app/gstappsink.h>
#include <gst/audio/audio.h>

#include <cmath>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

using namespace McpTime;

namespace {

constexpr int kCacheVersion = 1;      // raise when a measurement changes
constexpr int kBucket = 1000;

QString S(const char *s) { return QString::fromLatin1(s); }

QJsonObject err(const QString &code, const QString &message, const QJsonObject &details = {})
{
    return EditCommands::error(code, message, details);
}

QVariant plain(const QVariant &v)
{
    return v.userType() == qMetaTypeId<QJSValue>() ? v.value<QJSValue>().toVariant() : v;
}

double round2(double v) { return std::round(v * 100.0) / 100.0; }
// null below the scale (silence).
QJsonValue level(double db) { return std::isfinite(db) ? QJsonValue(round2(db)) : QJsonValue(QJsonValue::Null); }
double toDb(double linear) { return linear > 0 ? 20.0 * std::log10(linear) : -INFINITY; }

QByteArray fileStamp(const QString &path)
{
    const QFileInfo fi(path);
    return QStringLiteral("%1|%2|%3\n").arg(fi.absoluteFilePath()).arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch()).toUtf8();
}

// Where the result `key` of a kind is, or where it goes.
QString cachePath(const QString &kindDir, const QString &key)
{
    int n = 0;
    for (; QFileInfo::exists(kindDir + QStringLiteral("/%1").arg(n)); ++n) {
        const QString p = kindDir + QStringLiteral("/%1/%2.json").arg(n).arg(key);
        if (QFileInfo::exists(p)) return p;
    }
    if (n > 0 && QDir(kindDir + QStringLiteral("/%1").arg(n - 1)).entryList(QDir::Files).size() < kBucket) --n;
    return kindDir + QStringLiteral("/%1/%2.json").arg(n).arg(key);
}

// ---- pipelines ---------------------------------------------------------------

GstElement *makeSink()
{
    GstElement *sink = gst_element_factory_make("appsink", "sink");
    GstCaps *caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, GST_AUDIO_NE(F32), "layout",
                                        G_TYPE_STRING, "interleaved", nullptr);
    g_object_set(sink, "caps", caps, "sync", FALSE, "max-buffers", 32, "enable-last-sample", FALSE, nullptr);
    gst_caps_unref(caps);
    return sink;
}

// The first sound of the file, as GES takes it.
void onDecodedPad(GstElement *, GstPad *pad, gpointer convert)
{
    GstPad *sink = gst_element_get_static_pad(GST_ELEMENT(convert), "sink");
    if (!gst_pad_is_linked(sink)) gst_pad_link(pad, sink);
    gst_object_unref(sink);
}

GstElement *filePipeline(const QString &path)
{
    GstElement *pipeline = gst_pipeline_new("audio-analysis");
    GstElement *src = gst_element_factory_make("uridecodebin", nullptr);
    GstElement *convert = gst_element_factory_make("audioconvert", nullptr);
    GstElement *sink = makeSink();
    // only the sound: no video decoder is opened
    GstCaps *caps = gst_caps_new_empty_simple("audio/x-raw");
    g_object_set(src, "uri", QUrl::fromLocalFile(path).toEncoded().constData(), "caps", caps, "expose-all-streams", FALSE, nullptr);
    gst_caps_unref(caps);
    gst_bin_add_many(GST_BIN(pipeline), src, convert, sink, nullptr);
    gst_element_link(convert, sink);
    g_signal_connect(src, "pad-added", G_CALLBACK(onDecodedPad), convert);
    return pipeline;
}

QVector<double> channelWeights(const GstAudioInfo &info)
{
    QVector<double> w(info.channels, 1.0);
    if (info.channels < 3 || GST_AUDIO_INFO_IS_UNPOSITIONED(&info)) return w;
    for (int c = 0; c < info.channels; ++c) {
        switch (info.position[c]) {
        case GST_AUDIO_CHANNEL_POSITION_LFE1:
        case GST_AUDIO_CHANNEL_POSITION_LFE2: w[c] = 0.0; break;
        case GST_AUDIO_CHANNEL_POSITION_REAR_LEFT:
        case GST_AUDIO_CHANNEL_POSITION_REAR_RIGHT:
        case GST_AUDIO_CHANNEL_POSITION_SIDE_LEFT:
        case GST_AUDIO_CHANNEL_POSITION_SIDE_RIGHT: w[c] = 1.41; break;
        default: break;
        }
    }
    return w;
}

// ---- the measurements as they are kept in the cache -----------------------------

QJsonArray spansJson(const QVector<AudioAnalysis::Span> &spans, bool levels)
{
    QJsonArray out;
    for (const auto &s : spans) {
        QJsonArray row{TimeFmt::round6(s.start), TimeFmt::round6(s.end)};
        if (levels) {
            row.append(round2(toDb(s.peak)));
            row.append(int(s.channels));
            row.append(double(s.samples));
        }
        out.append(row);
    }
    return out;
}

QJsonObject rawJson(const AudioAnalysis::Result &r, const AudioAnalysis::Options &o, int rate, int channels)
{
    QJsonObject j{{S("duration"), r.duration}, {S("rate"), rate}, {S("channels"), channels}, {S("cut"), r.listsCut}};
    if (o.loudness) {
        QJsonArray curve;
        for (double v : r.curve) curve.append(level(v));
        j.insert(S("loudness"), QJsonObject{
            {S("integrated"), level(r.integrated)}, {S("range"), r.range < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(round2(r.range))},
            {S("truePeak"), level(toDb(r.truePeak))}, {S("samplePeak"), level(toDb(r.samplePeak))},
            {S("maxShortTerm"), level(r.maxShortTerm)}, {S("maxMomentary"), level(r.maxMomentary)},
            {S("curveStep"), r.curveStep}, {S("curve"), curve}});
    }
    if (o.clipping) {
        j.insert(S("clipping"), spansJson(r.clipping, true));
        j.insert(S("over"), spansJson(r.over, true));
        j.insert(S("overSamples"), double(r.overSamples));
    }
    if (o.silences) j.insert(S("silences"), spansJson(r.silences, false));
    if (o.beats) {
        QJsonArray t;
        for (double b : r.beats) t.append(std::round(b * 1000.0) / 1000.0);
        j.insert(S("beats"), QJsonObject{{S("tempo"), round2(r.tempo)}, {S("confidence"), round2(r.confidence)},
                                         {S("reliable"), r.beatsReliable}, {S("times"), t}});
    }
    return j;
}

} // namespace

// ---------------------------------------------------------------- set-up

AudioTools::AudioTools(EditCommands *edit, TimelineQueries *queries, QQmlEngine *engine, QObject *root, QObject *parent)
    : QObject(parent), m_edit(edit), m_queries(queries), m_engine(engine), m_root(root)
{
    m_worker.setObjectName(QStringLiteral("audioanalysis"));
}

AudioTools::~AudioTools()
{
    {
        QMutexLocker l(&m_mutex);
        m_quit = true;
        for (const auto &j : m_queue)
            if (j->pipeline) gst_object_unref(j->pipeline);
        m_queue.clear();
    }
    m_wake.wakeAll();
    m_worker.wait();
}

BackendManager *AudioTools::backend() const
{
    const int id = qmlTypeId("VideoEditor", 1, 0, "Backend");
    return m_engine && id >= 0 ? m_engine->singletonInstance<BackendManager *>(id) : nullptr;
}

void AudioTools::registerTools(ToolRegistry *registry)
{
    registry->registerAsyncTool(ToolRegistry::loadSpec(S("analyze_audio")), ToolRegistry::Mode::Read,
                                [this](const QJsonObject &a, const CallContext &c, ToolRegistry::Done done) {
                                    analyze(a, c, std::move(done));
                                });
}

// ---------------------------------------------------------------- the worker

void AudioTools::workLoop()
{
    // QThread priorities do nothing under Linux's normal scheduler; the nice
    // value of a thread does. This thread does most of the work, and the
    // decoders wait for it.
    setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), 10);
    for (;;) {
        std::shared_ptr<Job> job;
        {
            QMutexLocker l(&m_mutex);
            m_current.reset();
            while (m_queue.empty() && !m_quit) m_wake.wait(&m_mutex);
            if (m_quit) return;
            job = m_queue.front();
            m_queue.pop_front();
            m_current = job;
        }
        QString error;
        const QJsonObject raw = measure(*job, &error);
        if (error.isEmpty() && !job->cacheFile.isEmpty()) {
            QDir().mkpath(QFileInfo(job->cacheFile).absolutePath());
            QSaveFile f(job->cacheFile);
            if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(raw).toJson(QJsonDocument::Compact)) < 0 || !f.commit())
                qWarning() << "analyze_audio: result not kept:" << job->cacheFile << f.errorString();
        }
        // The mix goes away where it was made, once it stands still.
        QMetaObject::invokeMethod(this, [job, raw, error] {
            if (job->pipeline) gst_object_unref(job->pipeline);
            job->pipeline = nullptr;
            job->finished(raw, error);
        }, Qt::QueuedConnection);
    }
}

QJsonObject AudioTools::measure(Job &job, QString *error)
{
    const auto stopped = [&] { return m_quit || (job.cancelled && job.cancelled->load()); };
    if (stopped()) { *error = S("cancelled"); return {}; }
    GstElement *pipeline = job.pipeline ? job.pipeline : filePipeline(job.file);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    GstBus *bus = gst_element_get_bus(pipeline);
    std::unique_ptr<AudioAnalysis> analysis;
    int rate = 0, channels = 0;

    // true = the state change / seek is through
    const auto settled = [&] {
        QElapsedTimer t;
        t.start();
        while (!stopped()) {
            GstMessage *m = gst_bus_timed_pop_filtered(bus, 50 * GST_MSECOND, GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_ERROR));
            if (!m) {
                if (t.elapsed() < 30000) continue;
                *error = S("The sound could not be opened in time.");
                return false;
            }
            const bool ok = GST_MESSAGE_TYPE(m) == GST_MESSAGE_ASYNC_DONE;
            if (!ok) {
                GError *e = nullptr;
                gst_message_parse_error(m, &e, nullptr);
                *error = QString::fromUtf8(e->message);
                g_error_free(e);
            }
            gst_message_unref(m);
            return ok;
        }
        *error = S("cancelled");
        return false;
    };

    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    bool ok = settled();
    // Decoders with a memory (Opus, AAC) need a moment after a seek: a file is
    // read from a little earlier (cut off below), and not sought at its start.
    if (ok && (job.from > 0 || job.pipeline)) {
        const double at = job.pipeline ? job.from : std::max(0.0, job.from - 0.5);
        ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                              GST_SEEK_TYPE_SET, gint64(std::llround(at * GST_SECOND)),
                              job.to >= 0 ? GST_SEEK_TYPE_SET : GST_SEEK_TYPE_NONE,
                              job.to >= 0 ? gint64(std::llround(job.to * GST_SECOND)) : gint64(GST_CLOCK_TIME_NONE));
        if (!ok) *error = S("The sound cannot be read from the start of the range.");
        ok = ok && settled();
    }
    double length = job.to >= 0 ? job.to - job.from : 0;
    if (ok && job.to < 0) {
        gint64 d = 0;
        if (gst_element_query_duration(pipeline, GST_FORMAT_TIME, &d)) length = double(d) / GST_SECOND - job.from;
    }
    if (ok) gst_element_set_state(pipeline, GST_STATE_PLAYING);

    qint64 last = -1;                       // sample to stop at
    QElapsedTimer told, idle;
    told.start();
    idle.start();
    while (ok) {
        if (stopped()) { *error = S("cancelled"); ok = false; break; }
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND);
        if (!sample) {
            if (gst_app_sink_is_eos(GST_APP_SINK(sink))) break;
            if (GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR)) {
                GError *e = nullptr;
                gst_message_parse_error(m, &e, nullptr);
                *error = QString::fromUtf8(e->message);
                g_error_free(e);
                gst_message_unref(m);
                ok = false;
            } else if (idle.elapsed() > 60000) {
                *error = S("Reading the sound stopped.");
                ok = false;
            }
            continue;
        }
        idle.restart();
        GstAudioInfo info;
        gst_audio_info_init(&info);
        gst_audio_info_from_caps(&info, gst_sample_get_caps(sample));
        if (!analysis) {
            rate = info.rate;
            channels = info.channels;
            analysis = std::make_unique<AudioAnalysis>(rate, channels, channelWeights(info), job.options);
            if (job.to >= 0) last = std::llround((job.to - job.from) * rate);
        }
        GstBuffer *buf = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (info.rate != rate || info.channels != channels) {
            *error = S("The sound format changes inside the file.");
            ok = false;
        } else if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
            const float *x = reinterpret_cast<const float *>(map.data);
            qint64 n = qint64(map.size / (sizeof(float) * size_t(channels)));
            const guint64 at = gst_segment_to_stream_time(gst_sample_get_segment(sample), GST_FORMAT_TIME, GST_BUFFER_PTS(buf));
            if (GST_CLOCK_TIME_IS_VALID(at)) {
                // where the data really belongs: a late start or a hole is silence
                const qint64 pos = std::llround((double(at) / GST_SECOND - job.from) * rate), off = pos - analysis->frames();
                if (off > 0 && (analysis->frames() == 0 || off > rate / 200)) {
                    analysis->feedSilence(last >= 0 ? std::min(off, last - analysis->frames()) : off);
                } else if (off < 0 && (analysis->frames() == 0 || off < -rate / 200)) {
                    const qint64 skip = std::min(n, -off);
                    x += skip * channels;
                    n -= skip;
                }
            }
            if (last >= 0) n = std::min(n, last - analysis->frames());
            if (n > 0) analysis->feed(x, n);
            gst_buffer_unmap(buf, &map);
        }
        gst_sample_unref(sample);
        if (told.elapsed() > 500 && job.progress && length > 0 && rate) {
            told.restart();
            const double p = std::clamp(double(analysis->frames()) / rate / length, 0.0, 0.99);
            QMetaObject::invokeMethod(this, [f = job.progress, p] { f(p, S("Measuring the sound")); }, Qt::QueuedConnection);
        }
        if (last >= 0 && analysis && analysis->frames() >= last) break;
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(sink);
    if (!job.pipeline) gst_object_unref(pipeline);
    if (!ok) return {};
    if (!analysis) {
        *error = S("There is no sound in the range.");
        return {};
    }
    if (job.pad && last > analysis->frames()) analysis->feedSilence(last - analysis->frames());
    return rawJson(analysis->finish(), job.options, rate, channels);
}

// ---------------------------------------------------------------- the mix

GstElement *AudioTools::buildMix(const QVariantList &clips, QJsonArray *warnings, QString *error)
{
    QVariantList heard;
    for (const QVariant &v : clips)
        if (v.toMap().value(S("hasAudio")).toBool()) heard.append(v);
    // Always the original files, as in the export. Known to GES already from
    // the preview, except those only used inside timelines.
    QHash<QString, GESAsset *> assets, requested;
    for (const QString &path : NestedSource::mediaPaths(heard)) {
        if (!QFileInfo::exists(path)) {
            warnings->append(S("Not in the mix, the file is missing: ") + path);
            continue;
        }
        gchar *u = gst_filename_to_uri(path.toUtf8().constData(), nullptr);
        GError *e = nullptr;
        GESAsset *a = GES_ASSET(ges_uri_clip_asset_request_sync(u, &e));
        g_free(u);
        if (a) {
            GESAsset *target = ges_asset_get_proxy_target(a);   // borrowed
            requested.insert(path, a);
            if (!e) assets.insert(path, target ? target : a);
        }
        if (e) {
            warnings->append(QStringLiteral("Not in the mix, the file cannot be read: %1 (%2)").arg(path, QString::fromUtf8(e->message)));
            g_error_free(e);
        }
    }
    GstElement *pipeline = nullptr;
    {
        GlTimeline::GesGlModeGuard noGl(false);
        NestedSource::Context ctx;
        // the picture size only matters to titles and transforms, which are not built
        ctx.width = 1920;
        ctx.height = 1080;
        ctx.fpsNum = 30;
        ctx.projectDir = ProjectSettings::value(S("project/location")).toString();
        ctx.floatAudio = true;
        // Only used while the timeline is being built, but kept by nested clips: by value.
        ctx.asset = [assets](const QString &path) { return assets.value(path, nullptr); };
        GESTimeline *timeline = NestedSource::audioTimeline(clips, ctx);
        GstElement *src = gst_element_factory_make("gessrc", nullptr);
        pipeline = gst_pipeline_new("audio-analysis-mix");
        GstElement *sink = makeSink();
        gst_bin_add_many(GST_BIN(pipeline), src, sink, nullptr);
        g_object_set(src, "timeline", timeline, nullptr);
        if (!gst_element_link_pads(src, "audio_0", sink, "sink")) {
            *error = S("The mix could not be connected.");
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
    }
    for (GESAsset *a : requested) g_object_unref(a);
    return pipeline;
}

// ---------------------------------------------------------------- the tool

namespace {

// Where the first sample is on the timeline (or in the file) and in the source.
struct Place {
    double start = 0, source = 0, fps = 30;     // measured times t are media seconds after `source`
    double speed = 1;
    bool clip = false;

    double at(double t) const { return start + t / speed; }
    void put(QJsonObject *o, const char *name, double t) const
    {
        const QString n = S(name);
        o->insert(n + S("_s"), TimeFmt::round6(at(t)));
        o->insert(n + S("_tc"), TimeFmt::timecode(at(t), fps));
        o->insert(n + S("_frame"), double(TimeFmt::frameOf(at(t), fps)));
        if (clip) o->insert(n == S("start") ? S("sourceStart_s") : S("sourceEnd_s"), TimeFmt::round6(source + t));
    }
};

QJsonObject pagedSpans(const QJsonArray &rows, const Place &at, int offset, int limit, int channels, bool levels)
{
    double total = 0;
    for (const QJsonValue &v : rows) total += v.toArray().at(1).toDouble() - v.toArray().at(0).toDouble();
    QJsonArray out;
    for (int i = offset; i < rows.size() && out.size() < limit; ++i) {
        const QJsonArray r = rows.at(i).toArray();
        const double a = r.at(0).toDouble(), b = r.at(1).toDouble();
        QJsonObject o;
        at.put(&o, "start", a);
        at.put(&o, "end", b);
        o.insert(S("duration_s"), TimeFmt::round6((b - a) / at.speed));
        if (levels) {
            o.insert(S("peak_dBFS"), r.at(2));
            QJsonArray ch;
            for (int c = 0; c < channels && c < 31; ++c)
                if (r.at(3).toInt() & (1 << c)) ch.append(channels == 2 ? (c ? S("right") : S("left")) : channels == 1 ? S("mono") : QString::number(c + 1));
            o.insert(S("channels"), ch);
            o.insert(S("samples"), r.at(4));
        }
        out.append(o);
    }
    const int next = offset + int(out.size());
    return {{S("total"), int(rows.size())}, {S("totalDuration_s"), TimeFmt::round6(total)}, {S("ranges"), out},
            {S("nextOffset"), next < rows.size() ? QJsonValue(next) : QJsonValue(QJsonValue::Null)}};
}

} // namespace

void AudioTools::analyze(const QJsonObject &a, const CallContext &ctx, Done done)
{
    if (const QJsonObject g = m_queries->guard(); !g.isEmpty()) { done(g); return; }
    BackendManager *b = backend();
    if (!b) { done(err(S("engine_error"), S("Project bin not available."))); return; }
    const bool wholeTimeline = a.value(S("timeline")).toBool();
    const QString clipId = a.value(S("clipId")).toString(), itemId = a.value(S("binItemId")).toString();
    if (int(wholeTimeline) + int(a.contains(S("clipId"))) + int(a.contains(S("binItemId"))) != 1) {
        done(invalidArg(S("Give exactly one of clipId, binItemId or timeline:true.")));
        return;
    }
    const double fps = ToolRegistry::projectFps();
    TimeArg from, to;
    QJsonObject e = resolveTime(a, S("from"), fps, &from);
    if (e.isEmpty()) e = resolveTime(a, S("to"), fps, &to);
    if (!e.isEmpty()) { done(e); return; }
    if (from.given && to.given && to.seconds <= from.seconds) { done(invalidArg(S("The end of the range must be after its start."))); return; }

    AudioAnalysis::Options opt;
    if (a.contains(S("include"))) {
        opt.loudness = opt.clipping = opt.silences = false;
        for (const QJsonValue &v : a.value(S("include")).toArray()) {
            const QString w = v.toString();
            if (w == S("loudness")) opt.loudness = true;
            else if (w == S("clipping")) opt.clipping = true;
            else if (w == S("silences")) opt.silences = true;
            else if (w == S("beats")) opt.beats = true;
        }
    }
    opt.silenceDb = a.value(S("silenceThreshold_dB")).toDouble(opt.silenceDb);
    opt.silenceMinS = a.value(S("silenceMin_s")).toDouble(opt.silenceMinS);
    opt.curvePoints = a.value(S("curvePoints")).toInt(opt.curvePoints);
    const int offset = a.value(S("offset")).toInt(0), limit = a.value(S("limit")).toInt(100);

    // ---- what is measured
    auto job = std::make_shared<Job>();
    job->options = opt;
    Place place;
    place.fps = fps;
    QJsonObject target;
    QJsonArray warnings;
    QVariantList mix;          // clips to mix; else job->file
    bool isMix = false;
    const auto mixOf = [&](const char *fn, QObject *o, const QVariant &arg) {
        QVariant r;
        QMetaObject::invokeMethod(o, fn, Qt::DirectConnection, Q_RETURN_ARG(QVariant, r), Q_ARG(QVariant, arg));
        return plain(r).toList();
    };

    if (wholeTimeline) {
        isMix = true;
        mix = mixOf("getTimelineClipsForRender", m_root, QVariant());     // hidden and muted tracks left out
        double end = 0;
        for (const QJsonValue &v : m_edit->timelineState().value(S("clips")).toArray()) {
            const QJsonObject c = v.toObject();
            end = std::max(end, c.value(S("startTime")).toDouble() + c.value(S("durationSeconds")).toDouble());
        }
        if (end <= 0) { done(invalidArg(S("The timeline is empty."))); return; }
        job->from = from.given ? from.seconds : 0;
        job->to = to.given ? std::min(to.seconds, end) : end;
        if (job->from >= end) { done(invalidArg(QStringLiteral("The range starts behind the end of the timeline (%1 s).").arg(end))); return; }
        place.start = job->from;
        target = {{S("kind"), S("timeline")}};
        const QJsonObject listed = m_edit->listTimelines();
        for (const QJsonValue &v : listed.value(S("timelines")).toArray())
            if (v.toObject().value(S("active")).toBool()) {
                target.insert(S("timelineId"), v.toObject().value(S("id")));
                target.insert(S("name"), v.toObject().value(S("name")));
            }
    } else if (!clipId.isEmpty()) {
        QHash<QString, QJsonObject> clips;
        for (const QJsonValue &v : m_edit->timelineState().value(S("clips")).toArray())
            clips.insert(v.toObject().value(S("clipId")).toString(), v.toObject());
        if (!clips.contains(clipId)) { done(err(S("not_found"), S("No clip ") + clipId)); return; }
        QJsonObject c = clips.value(clipId);
        // the picture of a linked pair: its sound is the partner
        if (!c.value(S("hasAudio")).toBool() && c.value(S("isLinked")).toBool()) {
            const QJsonObject p = clips.value(c.value(S("linkedClipId")).toString());
            if (p.value(S("hasAudio")).toBool()) c = p;
        }
        if (!c.value(S("hasAudio")).toBool()) { done(invalidArg(QStringLiteral("Clip %1 has no sound.").arg(clipId))); return; }
        const double start = c.value(S("startTime")).toDouble(), len = c.value(S("durationSeconds")).toDouble();
        const double a0 = from.given ? std::max(start, from.seconds) : start, b0 = to.given ? std::min(start + len, to.seconds) : start + len;
        if (b0 - a0 < 1e-6) {
            done(invalidArg(QStringLiteral("The range does not touch clip %1 (%2 s to %3 s of the timeline).").arg(clipId).arg(start).arg(start + len)));
            return;
        }
        place.clip = true;
        place.start = a0;
        place.speed = c.value(S("speed")).toDouble(1.0);
        place.source = c.value(S("sourceOffset")).toDouble() + (a0 - start) * place.speed;
        job->from = place.source;
        job->to = place.source + (b0 - a0) * place.speed;
        target = {{S("kind"), S("clip")}, {S("clipId"), clipId}, {S("audioClipId"), c.value(S("clipId"))},
                  {S("trackId"), c.value(S("trackId"))}, {S("name"), c.value(S("itemName"))}};
        if (c.value(S("clipKind")).toString() == S("timeline")) {
            isMix = true;
            if (QObject *store = m_edit->timelineStore()) {
                QVariant r;
                QMetaObject::invokeMethod(store, "nestedClipsOf", Qt::DirectConnection, Q_RETURN_ARG(QVariant, r),
                                          Q_ARG(QVariant, c.value(S("timelineRef")).toString()), Q_ARG(QVariant, QVariant()));
                mix = plain(r).toList();
            }
        } else {
            job->file = ClipBuilder::localPath(c.value(S("itemPath")).toString());
        }
        for (const QJsonValue &v : QJsonDocument::fromJson(c.value(S("effects")).toString().toUtf8()).array())
            if (v.toObject().value(S("enabled")).toBool(true) && v.toObject().value(S("type")).toString() != S("transform")) {
                warnings.append(S("The clip has effects: they are not in this measurement of its source (timeline:true with the "
                                  "clip's range measures the sound with them)."));
                break;
            }
    } else {
        ProjectBinModel *bin = b->projectBinModel();
        const QModelIndex ix = bin->indexFromItemId(itemId);
        if (!ix.isValid() || bin->data(ix, ProjectBinModel::SyntheticRole).toBool() || bin->data(ix, ProjectBinModel::PseudoRole).toBool()) {
            done(err(S("not_found"), QStringLiteral("No bin item %1 (list_bin_items shows the ids).").arg(itemId)));
            return;
        }
        const bool media = !bin->data(ix, ProjectBinModel::IsFolderRole).toBool()
                           && bin->data(ix, ProjectBinModel::TypeRole).toString() != S("title");
        if (!media || !bin->data(ix, ProjectBinModel::AudioRole).toBool()) {
            done(invalidArg(QStringLiteral("Bin item %1 has no sound.").arg(itemId)));
            return;
        }
        job->file = ClipBuilder::localPath(bin->data(ix, ProjectBinModel::PathRole).toString());
        job->from = from.given ? from.seconds : 0;
        job->to = to.given ? to.seconds : -1;
        place.start = job->from;
        target = {{S("kind"), S("bin_item")}, {S("binItemId"), itemId}, {S("name"), bin->data(ix, ProjectBinModel::NameRole).toString()}};
    }
    if (!isMix && !QFileInfo::exists(job->file)) {
        done(err(S("invalid_argument"), S("The file is missing on disk: ") + job->file, QJsonObject{{S("missing"), true}}));
        return;
    }

    // ---- kept from an earlier call?
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(QStringLiteral("%1|%2|%3|%4%5%6%7|%8|%9|").arg(kCacheVersion).arg(job->from, 0, 'f', 6).arg(job->to, 0, 'f', 6)
                     .arg(int(opt.loudness)).arg(int(opt.clipping)).arg(int(opt.silences)).arg(int(opt.beats))
                     .arg(opt.silenceDb).arg(opt.silenceMinS).toUtf8() + QByteArray::number(opt.curvePoints) + '\n');
    if (isMix) {
        hash.addData(QJsonDocument(QJsonArray::fromVariantList(mix)).toJson(QJsonDocument::Compact));
        for (const QString &p : NestedSource::mediaPaths(mix)) hash.addData(fileStamp(p));
    } else {
        hash.addData(fileStamp(job->file));
    }
    if (!b->cacheManager()->cacheDir().isEmpty())
        job->cacheFile = cachePath(b->cacheManager()->cacheDir() + S("/audio-analysis/") + (isMix ? S("mix") : S("file")),
                                   QString::fromLatin1(hash.result().toHex()));

    const double revision = double(m_edit->revision());
    auto clock = std::make_shared<QElapsedTimer>();
    clock->start();
    const auto answer = [=](const QJsonObject &raw, bool cached, const QJsonArray &notes) {
        const double len = raw.value(S("duration")).toDouble();
        const int channels = raw.value(S("channels")).toInt();
        QJsonObject range;
        place.put(&range, "start", 0);
        place.put(&range, "end", len);
        range.insert(S("duration_s"), TimeFmt::round6(len / place.speed));
        QJsonObject out{{S("ok"), true}, {S("target"), target}, {S("measured"), isMix && !place.clip ? S("mix") : S("source")},
                        {S("range"), range}, {S("fps"), fps}, {S("fpsText"), fpsText(fps)}, {S("sampleRate"), raw.value(S("rate"))},
                        {S("channels"), channels}, {S("offset"), offset}, {S("limit"), limit}, {S("revision"), revision},
                        {S("cached"), cached}, {S("analysisTime_s"), std::round(clock->elapsed() / 10.0) / 100.0}};
        QJsonArray w = notes;
        if (opt.loudness) {
            const QJsonObject l = raw.value(S("loudness")).toObject();
            QJsonObject o{{S("integrated_LUFS"), l.value(S("integrated"))}, {S("range_LU"), l.value(S("range"))},
                          {S("truePeak_dBTP"), l.value(S("truePeak"))}, {S("samplePeak_dBFS"), l.value(S("samplePeak"))},
                          {S("maxShortTerm_LUFS"), l.value(S("maxShortTerm"))}, {S("maxMomentary_LUFS"), l.value(S("maxMomentary"))}};
            if (opt.curvePoints > 0)
                o.insert(S("curve"), QJsonObject{{S("start_s"), TimeFmt::round6(place.start)}, {S("step_s"), TimeFmt::round6(l.value(S("curveStep")).toDouble() / place.speed)},
                                                 {S("values_LUFS"), l.value(S("curve"))}});
            out.insert(S("loudness"), o);
        }
        if (opt.clipping) {
            QJsonObject o = pagedSpans(raw.value(S("clipping")).toArray(), place, offset, limit, channels, true);
            if (isMix) {
                QJsonObject over = pagedSpans(raw.value(S("over")).toArray(), place, offset, limit, channels, true);
                over.insert(S("samples"), raw.value(S("overSamples")));
                o.insert(S("overFullScale"), over);
            }
            out.insert(S("clipping"), o);
        }
        if (opt.silences) {
            QJsonObject o = pagedSpans(raw.value(S("silences")).toArray(), place, offset, limit, channels, false);
            o.insert(S("threshold_dB"), opt.silenceDb);
            o.insert(S("min_s"), opt.silenceMinS);
            out.insert(S("silences"), o);
        }
        if (opt.beats) {
            const QJsonObject r = raw.value(S("beats")).toObject();
            const bool reliable = r.value(S("reliable")).toBool();
            const QJsonArray all = r.value(S("times")).toArray();
            QJsonArray t, f, src;
            for (int i = offset; i < all.size() && t.size() < limit; ++i) {
                t.append(TimeFmt::round6(place.at(all.at(i).toDouble())));
                f.append(double(TimeFmt::frameOf(place.at(all.at(i).toDouble()), fps)));
                src.append(TimeFmt::round6(place.source + all.at(i).toDouble()));
            }
            const int next = offset + int(t.size());
            QJsonObject o{{S("reliable"), reliable}, {S("confidence"), r.value(S("confidence"))},
                          {S("tempo_BPM"), reliable ? QJsonValue(r.value(S("tempo")).toDouble() * place.speed) : QJsonValue(QJsonValue::Null)}, {S("total"), int(all.size())},
                          {S("times_s"), t}, {S("frames"), f}, {S("downbeats"), QJsonValue(QJsonValue::Null)},
                          {S("nextOffset"), next < all.size() ? QJsonValue(next) : QJsonValue(QJsonValue::Null)}};
            if (place.clip) o.insert(S("sourceTimes_s"), src);
            if (!reliable) o.insert(S("message"), S("No steady beat found (speech, noise, free rhythm, several tempos, or too short)."));
            out.insert(S("beats"), o);
        }
        if (raw.value(S("cut")).toBool()) w.append(QStringLiteral("More than %1 places: the lists end there.").arg(AudioAnalysis::kMaxSpans));
        out.insert(S("warnings"), w);
        return out;
    };

    QFile kept(job->cacheFile);
    if (!job->cacheFile.isEmpty() && kept.open(QIODevice::ReadOnly)) {
        const QJsonObject raw = QJsonDocument::fromJson(kept.readAll()).object();
        if (raw.contains(S("duration"))) {
            if (isMix)
                for (const QString &p : NestedSource::mediaPaths(mix))
                    if (!QFileInfo::exists(p)) warnings.append(S("Not in the mix, the file is missing: ") + p);
            done(answer(raw, true, warnings));
            return;
        }
    }

    if (isMix) {
        QString error;
        job->pad = true;
        job->pipeline = buildMix(mix, &warnings, &error);
        if (!job->pipeline) { done(err(S("engine_error"), error)); return; }
        qInfo() << "analyze_audio: mix of" << mix.size() << "clips built in" << clock->elapsed() << "ms";
    }
    job->cancelled = ctx.cancelled;
    job->progress = ctx.progress;
    job->finished = [done, answer, warnings](const QJsonObject &raw, const QString &error) {
        if (error.isEmpty()) done(answer(raw, false, warnings));
        else if (error == S("cancelled")) done(err(S("cancelled"), S("The analysis was cancelled.")));
        else done(err(S("engine_error"), S("The sound could not be read: ") + error));
    };
    {
        QMutexLocker l(&m_mutex);
        m_queue.push_back(job);
    }
    if (!m_worker.isRunning()) m_worker.start();
    m_wake.wakeOne();
}
