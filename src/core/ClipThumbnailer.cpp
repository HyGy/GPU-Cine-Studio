#include <QThread>
#include <QRegularExpression>
#include "ClipThumbnailer.h"
#include "GstElementDiscovery.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <QDebug>
#include <QQuickTextureFactory>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>

namespace {

// Video decoders. A GPU decoder (nvcodec, va) is only accepted when it belongs
// to the chosen device (its factory name is in the allowed set). A software
// decoder is rejected while the chosen device has a decoder for the very caps
// at hand - the ranks decide otherwise (the preview's backend may have demoted
// this device's decoders below the software ones) - and accepted for a codec
// the device cannot decode. GstAutoplugSelectResult is a plugin-private enum:
// 0 try, 1 expose, 2 skip.
constexpr int kAutoplugTry = 0, kAutoplugSkip = 2;
int onAutoplugSelect(GstElement *, GstPad *, GstCaps *caps, GstElementFactory *factory, gpointer userData)
{
    const auto *allowed = static_cast<const QStringList *>(userData);
    if (!gst_element_factory_list_is_type(factory, GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO))
        return kAutoplugTry;
    if (GstElementDiscovery::backendOfFeature(GST_PLUGIN_FEATURE(factory)) != QLatin1String("cpu"))
        return allowed->contains(QString::fromUtf8(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))))
                   ? kAutoplugTry : kAutoplugSkip;
    for (const QString &name : *allowed) {
        GstElementFactory *hw = gst_element_factory_find(name.toUtf8().constData());
        if (!hw) continue;
        const bool can = gst_element_factory_can_sink_any_caps(hw, caps);
        gst_object_unref(hw);
        if (can) return kAutoplugSkip;
    }
    return kAutoplugTry;
}

void onPadAdded(GstElement *, GstPad *pad, gpointer userData)
{
    GstElement *convert = GST_ELEMENT(userData);
    GstPad *sink = gst_element_get_static_pad(convert, "sink");
    if (sink && !gst_pad_is_linked(sink)) {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        if (!caps) caps = gst_pad_query_caps(pad, nullptr);
        const bool video = caps && gst_caps_get_size(caps) > 0
            && g_str_has_prefix(gst_structure_get_name(gst_caps_get_structure(caps, 0)), "video/");
        // nvcodec decoders only output CUDA memory: download it to system
        // memory (the small thumbnail frame) before the software converter.
        const bool cuda = video && gst_caps_features_contains(gst_caps_get_features(caps, 0), "memory:CUDAMemory");
        if (caps) gst_caps_unref(caps);
        if (video && cuda) {
            GstElement *dl = gst_element_factory_make("cudadownload", nullptr);
            GstElement *pipeline = convert ? GST_ELEMENT(gst_element_get_parent(convert)) : nullptr;
            if (dl && pipeline) {
                gst_bin_add(GST_BIN(pipeline), dl);
                gst_element_sync_state_with_parent(dl);
                GstPad *dlSink = gst_element_get_static_pad(dl, "sink");
                GstPad *dlSrc = gst_element_get_static_pad(dl, "src");
                gst_pad_link(dlSrc, sink);
                gst_pad_link(pad, dlSink);
                gst_object_unref(dlSink);
                gst_object_unref(dlSrc);
            } else if (dl) {
                gst_object_unref(dl);
            }
            if (pipeline) gst_object_unref(pipeline);
        } else if (video) {
            gst_pad_link(pad, sink);
        }
    }
    if (sink) gst_object_unref(sink);
}

// Names of the video decoder elements inside the pipeline.
QString decoderNames(GstElement *pipeline)
{
    QStringList names;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue v = G_VALUE_INIT;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &v)) {
        case GST_ITERATOR_OK: {
            GstElement *e = GST_ELEMENT(g_value_get_object(&v));
            if (GstElementFactory *f = gst_element_get_factory(e)) {
                const gchar *klass = gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS);
                if (klass && g_strrstr(klass, "Decoder") && g_strrstr(klass, "Video"))
                    names << QString::fromUtf8(GST_OBJECT_NAME(f));
            }
            g_value_reset(&v);
            break;
        }
        case GST_ITERATOR_RESYNC: gst_iterator_resync(it); names.clear(); break;
        default: done = true; break;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return names.join(QLatin1Char(','));
}

class ThumbProvider : public QQuickAsyncImageProvider
{
public:
    explicit ThumbProvider(ClipThumbnailer *o) : m_owner(o) {}
    QQuickImageResponse *requestImageResponse(const QString &id, const QSize &) override
    {
        return m_owner->request(id);
    }
private:
    ClipThumbnailer *m_owner;
};

} // namespace

// ---- response -------------------------------------------------------------

QQuickTextureFactory *ClipThumbResponse::textureFactory() const
{
    return m_image.isNull() ? nullptr : QQuickTextureFactory::textureFactoryForImage(m_image);
}

void ClipThumbResponse::finish(const QImage &img, const QString &error)
{
    m_image = img;
    m_error = img.isNull() ? (error.isEmpty() ? QStringLiteral("no thumbnail") : error) : QString();
    emit finished();
}

// ---- thumbnailer ----------------------------------------------------------

ClipThumbnailer::ClipThumbnailer(QObject *parent)
    : QObject(parent)
{
    m_worker.setObjectName(QStringLiteral("clipthumb"));
    m_worker.start(QThread::LowPriority);
}

ClipThumbnailer::~ClipThumbnailer()
{
    {
        QMutexLocker l(&m_mutex);
        m_quit = true;
        m_queue.clear();
    }
    m_wake.wakeAll();
    m_worker.wait(8000);
}

QString ClipThumbnailer::cacheDir() const
{
    QMutexLocker l(&m_mutex);
    return m_cacheDir;
}

void ClipThumbnailer::setCacheDir(const QString &dir)
{
    {
        QMutexLocker l(&m_mutex);
        if (m_cacheDir == dir) return;
        m_cacheDir = dir;
    }
    emit cacheDirChanged();
}

QString ClipThumbnailer::lastDecoders() const
{
    QMutexLocker l(&m_mutex);
    return m_lastDecoders;
}

QString ClipThumbnailer::decodeDevice() const
{
    QMutexLocker l(&m_mutex);
    return m_deviceId;
}

void ClipThumbnailer::setDecodePolicy(const QString &deviceId, const QStringList &hwElements)
{
    {
        QMutexLocker l(&m_mutex);
        const bool sw = deviceId.isEmpty() || deviceId == QLatin1String("cpu") || hwElements.isEmpty();
        m_deviceId = sw ? QStringLiteral("cpu") : deviceId;
        m_hwElements = sw ? QStringList() : hwElements;
    }
    emit statsChanged();
}

QString ClipThumbnailer::url(const QString &mediaPath, int mediaMs, int width) const
{
    QString p = mediaPath;
    if (p.startsWith(QLatin1String("file://"))) p = QUrl(p).toLocalFile();
    const QByteArray enc = p.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    return QStringLiteral("image://clipthumb/%1/%2/%3").arg(QString::fromLatin1(enc)).arg(mediaMs).arg(width);
}

QQuickAsyncImageProvider *ClipThumbnailer::createProvider()
{
    return new ThumbProvider(this);
}

ClipThumbResponse *ClipThumbnailer::request(const QString &id)
{
    auto *resp = new ClipThumbResponse;
    const QStringList parts = id.split(QLatin1Char('/'));
    Job job;
    bool ok = parts.size() >= 3;
    if (ok) {
        const QByteArray raw = QByteArray::fromBase64(parts[0].toLatin1(),
                                                      QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        job.path = QString::fromUtf8(raw);
        job.ms = parts[1].toLongLong(&ok);
        bool ok2 = false;
        job.width = parts[2].toInt(&ok2);
        ok = ok && ok2 && job.width > 0 && job.width <= 1024 && !job.path.isEmpty();
    }
    if (!ok) {
        QMetaObject::invokeMethod(this, [resp]() { resp->finish(QImage(), QStringLiteral("bad thumbnail id")); },
                                  Qt::QueuedConnection);
        return resp;
    }
    job.response = resp;
    job.cancelled = resp->m_cancelled;
    {
        QMutexLocker l(&m_mutex);
        // Newest request first: what the user scrolled to is what is on screen.
        m_queue.push_front(std::move(job));
        // Bounded: under a fast scroll/zoom the oldest requests are stale;
        // drop them (QML re-requests what is still visible on its next settle).
        while (m_queue.size() > 256) {
            Job old = std::move(m_queue.back());
            m_queue.pop_back();
            QPointer<ClipThumbResponse> r = old.response;
            QMetaObject::invokeMethod(this, [r]() { if (r) r->finish(QImage(), QStringLiteral("dropped")); },
                                      Qt::QueuedConnection);
        }
    }
    m_wake.wakeOne();
    return resp;
}

// thumbs/w<width>/<n>/<sha1>.jpg: one folder per picture size, in it numbered
// folders of 1000 files (0 = the first 1000, 1 = the next, ...). Which one a file
// is in comes from an index read from the disk once per size. Worker thread only.
QString ClipThumbnailer::cachePathFor(const QString &path, qint64 ms, int width)
{
    QString dir;
    {
        QMutexLocker l(&m_mutex);
        dir = m_cacheDir;
    }
    if (dir.isEmpty()) return QString();
    const QFileInfo fi(path);
    if (!fi.exists()) return QString();
    const QByteArray key = QStringLiteral("%1|%2|%3|%4")
        .arg(fi.absoluteFilePath()).arg(fi.lastModified().toMSecsSinceEpoch()).arg(ms).arg(width).toUtf8();
    const QString name = QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha1).toHex())
                         + QLatin1String(".jpg");
    if (m_indexRoot != dir) {
        m_indexRoot = dir;
        m_index.clear();
        // Files of the former flat layout: nothing would ever read them again.
        static const QRegularExpression flat(QStringLiteral("^[0-9a-f]{40}\\.jpg$"));
        const QStringList loose = QDir(dir).entryList(QStringList{QStringLiteral("*.jpg")}, QDir::Files | QDir::NoSymLinks);
        for (const QString &f : loose)
            if (flat.match(f).hasMatch()) QFile::remove(dir + QLatin1Char('/') + f);
    }
    const QString sizeDir = dir + QStringLiteral("/w%1").arg(width);
    auto it = m_index.find(width);
    if (it == m_index.end()) {
        it = m_index.insert(width, {});
        const QStringList buckets = QDir(sizeDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        for (const QString &b : buckets) {
            bool num = false;
            const int n = b.toInt(&num);
            if (!num) continue;
            const QStringList files = QDir(sizeDir + QLatin1Char('/') + b).entryList(QStringList{QStringLiteral("*.jpg")}, QDir::Files);
            for (const QString &f : files) it->insert(f, n);
        }
    }
    auto f = it->constFind(name);
    const int bucket = f != it->constEnd() ? *f : int(it->size() / 1000);
    if (f == it->constEnd()) it->insert(name, bucket);
    return sizeDir + QStringLiteral("/%1/").arg(bucket) + name;
}

void ClipThumbnailer::workLoop()
{
    for (;;) {
        Job job;
        {
            QMutexLocker l(&m_mutex);
            while (m_queue.empty() && !m_quit) m_wake.wait(&m_mutex);
            if (m_quit) return;
            job = std::move(m_queue.front());
            m_queue.pop_front();
        }
        if (job.cancelled && job.cancelled->load()) continue;
        bool fromDisk = false;
        QString err;
        const QImage img = produce(job, &fromDisk, &err);
        if (img.isNull()) ++m_failed; else if (fromDisk) ++m_diskHits; else ++m_produced;
        QPointer<ClipThumbResponse> resp = job.response;
        // Back on the GUI thread: the response may be gone by then.
        QMetaObject::invokeMethod(this, [this, resp, img, err]() {
            if (resp) resp->finish(img, err);
            emit statsChanged();
        }, Qt::QueuedConnection);
    }
}

QImage ClipThumbnailer::produce(const Job &job, bool *fromDisk, QString *error)
{
    const QString cp = cachePathFor(job.path, job.ms, job.width);
    if (!cp.isEmpty()) {
        QImage cached(cp);
        if (!cached.isNull()) { *fromDisk = true; return cached; }
    }
    QStringList hw;
    QString device;
    {
        QMutexLocker l(&m_mutex);
        hw = m_hwElements;
        device = m_deviceId;
    }
    QImage img = decode(job.path, job.ms, job.width, error, hw);
    if (img.isNull() && !hw.isEmpty() && *error != QLatin1String("file missing")) {
        // NVDEC / VA-API can refuse to open once when the device is busy (seen
        // with the preview pipeline starting at the same moment): one more try
        // on the device before falling back to software.
        QThread::msleep(60);
        error->clear();
        img = decode(job.path, job.ms, job.width, error, hw);
    }
    if (img.isNull() && !hw.isEmpty()) {
        // The device could not decode this file (codec/profile unsupported or
        // the pipeline failed): software, and say so once per device.
        bool first;
        {
            QMutexLocker l(&m_mutex);
            first = !m_loggedFallback.contains(device);
            m_loggedFallback.insert(device);
        }
        if (first)
            qWarning().noquote() << "ClipThumbnailer: decoding on" << device << "failed (" << *error
                                 << ") - falling back to software decoding (logged once per device)";
        error->clear();
        img = decode(job.path, job.ms, job.width, error, QStringList());
    }
    if (!img.isNull() && !cp.isEmpty()) {
        QDir().mkpath(QFileInfo(cp).absolutePath());
        img.save(cp + QLatin1String(".tmp.jpg"), "JPG", 88);
        QFile::remove(cp);
        QFile::rename(cp + QLatin1String(".tmp.jpg"), cp);
    }
    return img;
}

QImage ClipThumbnailer::decode(const QString &path, qint64 ms, int width, QString *error, const QStringList &hwElements)
{
    if (!QFileInfo::exists(path)) { *error = QStringLiteral("file missing"); return QImage(); }
    const QByteArray uri = QUrl::fromLocalFile(path).toEncoded();

    GstElement *pipeline = gst_pipeline_new("clipthumb");
    GstElement *src = gst_element_factory_make("uridecodebin", nullptr);
    GstElement *convert = gst_element_factory_make("videoconvert", nullptr);
    GstElement *scale = gst_element_factory_make("videoscale", nullptr);
    GstElement *sink = gst_element_factory_make("appsink", nullptr);
    if (!pipeline || !src || !convert || !scale || !sink) {
        *error = QStringLiteral("pipeline elements missing");
        if (pipeline) gst_object_unref(pipeline);
        return QImage();
    }
    // System memory; a chosen NVIDIA device additionally may deliver CUDA memory
    // (nvcodec has no system-memory output), downloaded in onPadAdded.
    GstCaps *rawCaps = gst_caps_from_string(
        hwElements.isEmpty() ? "video/x-raw" : "video/x-raw; video/x-raw(memory:CUDAMemory)");
    g_object_set(src, "uri", uri.constData(), "caps", rawCaps, nullptr);
    gst_caps_unref(rawCaps);
    GstCaps *outCaps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "BGRA",
                                           "width", G_TYPE_INT, width,
                                           "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, nullptr);
    g_object_set(sink, "caps", outCaps, "sync", FALSE, "max-buffers", 1, "drop", FALSE,
                 "enable-last-sample", FALSE, nullptr);
    gst_caps_unref(outCaps);
    gst_bin_add_many(GST_BIN(pipeline), src, convert, scale, sink, nullptr);
    gst_element_link_many(convert, scale, sink, nullptr);
    g_signal_connect(src, "pad-added", G_CALLBACK(onPadAdded), convert);
    g_signal_connect(src, "autoplug-select", G_CALLBACK(onAutoplugSelect), const_cast<QStringList *>(&hwElements));

    QImage result;
    GstBus *bus = gst_element_get_bus(pipeline);
    auto waitDone = [&](GstClockTime timeout) {
        GstMessage *m = gst_bus_timed_pop_filtered(bus, timeout,
            GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_ERROR));
        if (!m) { *error = QStringLiteral("timeout"); return false; }
        const bool ok = GST_MESSAGE_TYPE(m) == GST_MESSAGE_ASYNC_DONE;
        if (!ok) {
            GError *e = nullptr;
            gst_message_parse_error(m, &e, nullptr);
            *error = e ? QString::fromUtf8(e->message) : QStringLiteral("error");
            if (e) g_error_free(e);
        }
        gst_message_unref(m);
        return ok;
    };

    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    bool ok = waitDone(8 * GST_SECOND);
    if (ok && ms > 0) {
        // A still image cannot seek; its single frame is the thumbnail then.
        if (gst_element_seek_simple(pipeline, GST_FORMAT_TIME,
                                    GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), ms * GST_MSECOND))
            ok = waitDone(8 * GST_SECOND);
    }
    if (ok) {
        const QString dec = decoderNames(pipeline);
        GstSample *sample = gst_app_sink_try_pull_preroll(GST_APP_SINK(sink), 2 * GST_SECOND);
        if (sample) {
            GstCaps *caps = gst_sample_get_caps(sample);
            GstVideoInfo info;
            GstBuffer *buf = gst_sample_get_buffer(sample);
            GstVideoFrame frame;
            if (caps && buf && gst_video_info_from_caps(&info, caps)
                && gst_video_frame_map(&frame, &info, buf, GST_MAP_READ)) {
                const QImage view(static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)),
                                  GST_VIDEO_FRAME_WIDTH(&frame), GST_VIDEO_FRAME_HEIGHT(&frame),
                                  GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), QImage::Format_ARGB32);
                result = view.copy();   // detach from the mapped buffer
                gst_video_frame_unmap(&frame);
            }
            gst_sample_unref(sample);
            QMutexLocker l(&m_mutex);
            m_lastDecoders = dec;
        } else if (error->isEmpty()) {
            *error = QStringLiteral("no frame");
        }
        qInfo().noquote() << "ClipThumbnailer:" << QFileInfo(path).fileName() << "@" << ms << "ms decoder" << dec
                          << (result.isNull() ? "FAILED" : "ok");
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    return result;
}
