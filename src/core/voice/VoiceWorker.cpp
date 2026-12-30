#include "VoiceWorker.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
constexpr int kRate = 48000;
constexpr qint64 kPiece = 120 * kRate, kLead = 10 * kRate, kFade = kRate / 20;
constexpr qint64 kTail = 1440;      // the program leaves out this much at the end: its own delay
using Samples = std::vector<qint16>;

int out = -1;
struct Problem { QString text; };

void say(const QJsonObject &o)
{
    const QByteArray b = QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
    for (qsizetype at = 0; at < b.size();) {
        const ssize_t n = ::write(out, b.constData() + at, size_t(b.size() - at));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(0);
        at += n;
    }
}

// The sizes are 32 bit numbers: too small for a very long recording, where they stay at the
// largest one. gcsvoice goes by the length of the file.
QByteArray header(int channels, qint64 bytes)
{
    QByteArray h(44, 0);
    char *p = h.data();
    const auto put32 = [p](int at, qint64 v) { qToLittleEndian(quint32(std::min<qint64>(v, 0xFFFFFFFF)), p + at); };
    const auto put16 = [p](int at, int v) { qToLittleEndian(quint16(v), p + at); };
    memcpy(p, "RIFF", 4); put32(4, bytes + 36); memcpy(p + 8, "WAVEfmt ", 8);
    put32(16, 16); put16(20, 1); put16(22, channels); put32(24, kRate); put32(28, kRate * 2 * channels);
    put16(32, 2 * channels); put16(34, 16); memcpy(p + 36, "data", 4); put32(40, bytes);
    return h;
}

void write(QFile &f, const void *data, qint64 n)
{
    if (f.write(static_cast<const char *>(data), n) != n) throw Problem{QStringLiteral("The cleaned sound cannot be written: ") + f.errorString()};
}

// One piece through the program; the answer is as long as what went in.
Samples clean(const QString &program, const QString &dir, Samples piece, int channels)
{
    const size_t length = piece.size();
    piece.resize(length + size_t(kTail * channels), 0);
    const qint64 bytes = qint64(piece.size() * 2);
    const QString in = dir + QStringLiteral("/piece.wav"), result = dir + QStringLiteral("/clean/piece.wav");
    QFile f(in);
    if (!f.open(QIODevice::WriteOnly)) throw Problem{QStringLiteral("No room for the work files: ") + f.errorString()};
    write(f, header(channels, bytes).constData(), 44);
    write(f, piece.data(), bytes);
    f.close();
    if (f.error() != QFileDevice::NoError) throw Problem{QStringLiteral("No room for the work files: ") + f.errorString()};
    QFile::remove(result);
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.setChildProcessModifier([] { prctl(PR_SET_PDEATHSIG, SIGKILL); });     // it ends with us
    p.start(program, {QStringLiteral("-D"), QStringLiteral("-o"), dir + QStringLiteral("/clean"), in});
    if (!p.waitForStarted(-1)) throw Problem{QStringLiteral("The model cannot be started: ") + p.errorString()};
    p.waitForFinished(-1);
    const QByteArray log = p.readAll();
    QFile r(result);
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0 || !r.open(QIODevice::ReadOnly)) {
        fprintf(stderr, "%s\n", log.constData());
        throw Problem{QStringLiteral("The model stopped with an error.")};
    }
    const QByteArray all = r.readAll();
    qsizetype at = 12;
    while (at + 8 <= all.size() && memcmp(all.constData() + at, "data", 4) != 0) {
        const quint32 n = qFromLittleEndian<quint32>(all.constData() + at + 4);
        at += 8 + qsizetype(n) + (n & 1);
    }
    at += 8;
    if (at > all.size()) throw Problem{QStringLiteral("The model gave no sound.")};
    Samples s(size_t(all.size() - at) / 2);
    memcpy(s.data(), all.constData() + at, s.size() * 2);
    // (a frame or two of the end may still be missing)
    if (s.size() + size_t(kRate / 10 * channels) < length) throw Problem{QStringLiteral("The model gave too little sound.")};
    s.resize(length, 0);
    return s;
}

// Puts the pieces together.
class Cleaner
{
public:
    Cleaner(QString program, QString dir, const QString &path) : m_program(std::move(program)), m_dir(std::move(dir)), m_out(path)
    {
        if (!m_out.open(QIODevice::WriteOnly)) throw Problem{QStringLiteral("The cleaned sound cannot be written: ") + m_out.errorString()};
        write(m_out, header(1, 0).constData(), 44);
    }
    int channels = 0;
    qint64 frames() const { return m_done + qint64(m_new.size()) / std::max(1, channels); }
    void add(const qint16 *s, size_t n)
    {
        m_new.insert(m_new.end(), s, s + n);
        while (qint64(m_new.size()) >= kPiece * channels) piece(size_t(kPiece * channels));
    }
    void silence(qint64 n)
    {
        const Samples quiet(size_t(kRate * channels), 0);
        for (; n > 0; n -= kRate) add(quiet.data(), size_t(std::min<qint64>(n, kRate) * channels));
    }
    void finish()
    {
        if (!m_new.empty()) piece(m_new.size());
        write(m_out, m_held.data(), qint64(m_held.size() * 2));
        const qint64 bytes = m_out.pos() - 44;
        m_out.seek(0);
        write(m_out, header(channels, bytes).constData(), 44);
        m_out.close();
        if (m_out.error() != QFileDevice::NoError) throw Problem{QStringLiteral("The cleaned sound cannot be written: ") + m_out.errorString()};
    }

private:
    void piece(size_t n)
    {
        Samples in = m_lead;
        in.insert(in.end(), m_new.begin(), m_new.begin() + long(n));
        Samples s = clean(m_program, m_dir, in, channels);
        // The last bit of the piece before is still here: it goes over into this one's.
        const size_t fade = m_held.size(), from = m_lead.size() - fade;
        for (size_t i = 0; i < fade; ++i) {
            const double a = double(i / size_t(channels) + 1) / double(fade / size_t(channels) + 1);
            s[from + i] = qint16(qRound(m_held[i] * (1 - a) + s[from + i] * a));
        }
        const size_t hold = std::min(size_t(kFade * channels), n);
        write(m_out, s.data() + from, qint64((s.size() - from - hold) * 2));
        m_held.assign(s.end() - long(hold), s.end());
        m_lead.assign(in.end() - long(std::min(in.size(), size_t(kLead * channels))), in.end());
        m_new.erase(m_new.begin(), m_new.begin() + long(n));
        m_done += qint64(n) / channels;
    }
    QString m_program, m_dir;
    QFile m_out;
    Samples m_new, m_lead, m_held;
    qint64 m_done = 0;
};

void onPad(GstElement *, GstPad *pad, gpointer convert)     // the first sound, as GES takes it
{
    GstPad *sink = gst_element_get_static_pad(GST_ELEMENT(convert), "sink");
    if (!gst_pad_is_linked(sink)) gst_pad_link(pad, sink);
    gst_object_unref(sink);
}

void read(const QString &path, Cleaner &to)
{
    GstElement *pipeline = gst_pipeline_new("voice");
    GstElement *src = gst_element_factory_make("uridecodebin", nullptr), *convert = gst_element_factory_make("audioconvert", nullptr),
               *rate = gst_element_factory_make("audioresample", nullptr), *sink = gst_element_factory_make("appsink", nullptr);
    if (!src || !convert || !rate || !sink) throw Problem{QStringLiteral("GStreamer's sound elements are missing.")};
    GstCaps *caps = gst_caps_new_empty_simple("audio/x-raw");       // no video decoder is opened
    g_object_set(src, "uri", QUrl::fromLocalFile(path).toEncoded().constData(), "caps", caps, "expose-all-streams", FALSE, nullptr);
    gst_caps_unref(caps);
    caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout", G_TYPE_STRING, "interleaved",
                               "rate", G_TYPE_INT, kRate, "channels", GST_TYPE_INT_RANGE, 1, 2, nullptr);
    g_object_set(sink, "caps", caps, "sync", FALSE, "max-buffers", 32, "enable-last-sample", FALSE, nullptr);
    gst_caps_unref(caps);
    gst_bin_add_many(GST_BIN(pipeline), src, convert, rate, sink, nullptr);
    gst_element_link_many(convert, rate, sink, nullptr);
    g_signal_connect(src, "pad-added", G_CALLBACK(onPad), convert);
    GstBus *bus = gst_element_get_bus(pipeline);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    QString error;
    gint64 length = 0;
    int told = 0;
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND);
        if (!sample) {
            if (gst_app_sink_is_eos(GST_APP_SINK(sink))) break;
            if (GstMessage *m = gst_bus_pop_filtered(bus, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
                if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
                    GError *e = nullptr;
                    gst_message_parse_error(m, &e, nullptr);
                    error = QString::fromUtf8(e->message);
                    g_error_free(e);
                }
                gst_message_unref(m);
                break;
            }
            GstPad *in = gst_element_get_static_pad(convert, "sink");
            GstState state = GST_STATE_NULL;
            const bool linked = gst_pad_is_linked(in);
            gst_object_unref(in);
            if (!linked && gst_element_get_state(src, &state, nullptr, 0) == GST_STATE_CHANGE_SUCCESS && state >= GST_STATE_PAUSED) break;
            continue;
        }
        if (!to.channels) gst_structure_get_int(gst_caps_get_structure(gst_sample_get_caps(sample), 0), "channels", &to.channels);
        GstBuffer *buf = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
            const guint64 t = gst_segment_to_stream_time(gst_sample_get_segment(sample), GST_FORMAT_TIME, GST_BUFFER_PTS(buf));
            const qint16 *s = reinterpret_cast<const qint16 *>(map.data);
            size_t n = map.size / 2, skip = 0;
            // the sound stands where its time says: a hole is silence, what comes twice is left out
            // (differences of rounding do not count)
            if (GST_CLOCK_TIME_IS_VALID(t)) {
                const qint64 off = qint64(gst_util_uint64_scale_round(t, kRate, GST_SECOND)) - to.frames();
                if (off > kRate / 1000 && off < qint64(kRate) * 3600 * 12) to.silence(off);
                else if (off < -kRate / 1000) skip = std::min(n, size_t(-off * to.channels));
            }
            to.add(s + skip, n - skip);
            gst_buffer_unmap(buf, &map);
        }
        gst_sample_unref(sample);
        if (length <= 0) gst_element_query_duration(pipeline, GST_FORMAT_TIME, &length);
        const int p = length > 0 ? int(100.0 * double(to.frames()) / kRate / (double(length) / GST_SECOND)) : 0;
        if (p > told) { told = p; say({{QStringLiteral("progress"), std::min(99, p) / 100.0}}); }
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    if (!error.isEmpty()) throw Problem{QStringLiteral("The sound cannot be read: ") + error};
    if (!to.frames()) throw Problem{QStringLiteral("There is no sound in this file.")};
}

void work(const QJsonObject &rq)
{
    const auto str = [&rq](const char *k) { return rq.value(QLatin1String(k)).toString(); };
    QElapsedTimer clock;
    clock.start();
    const QString target = str("out"), part = target + QStringLiteral(".part");
    // The pieces are beside the result: /tmp may be small, or memory.
    QTemporaryDir dir(target.isEmpty() ? QDir::tempPath() + QStringLiteral("/gcs-voice-XXXXXX") : target + QStringLiteral(".XXXXXX"));
    if (!dir.isValid()) throw Problem{QStringLiteral("No room for the work files: ") + dir.errorString()};
    if (rq.value(QLatin1String("test")).toBool()) {
        Samples s(kRate);
        quint32 n = 1;
        for (qint16 &v : s) { n = n * 1664525u + 1013904223u; v = qint16(int(n >> 22) - 512); }
        clean(str("program"), dir.path(), s, 1);
    } else {
        gst_init(nullptr, nullptr);
        try {
            Cleaner c(str("program"), dir.path(), part);
            read(str("media"), c);
            c.finish();
        } catch (const Problem &) {
            QFile::remove(part);
            throw;
        }
        QFile::remove(target);
        if (!QFile::rename(part, target)) throw Problem{QStringLiteral("The cleaned sound cannot be written: ") + target};
    }
    say({{QStringLiteral("done"), true}, {QStringLiteral("ms"), double(clock.elapsed())}});
}
}

int VoiceWorker::run(int, char **)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    // stdout is for the answers alone: whatever a library prints goes to the log
    out = dup(1);
    dup2(2, 1);
    setpriority(PRIO_PROCESS, 0, 10);
    QByteArray line;
    char c;
    while (::read(0, &c, 1) == 1 && c != '\n') line += c;
    std::thread([] {        // stdin closed: the editor is gone, or does not want it any more
        char b;
        while (::read(0, &b, 1) > 0) { }
        _exit(0);
    }).detach();
    try {
        work(QJsonDocument::fromJson(line).object());
    } catch (const Problem &p) {
        say({{QStringLiteral("error"), p.text}});
    }
    _exit(0);
}
