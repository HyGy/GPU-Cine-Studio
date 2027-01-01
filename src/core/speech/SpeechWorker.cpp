#include "SpeechWorker.h"
#include "SafetensorsModel.h"
#include "SpeechLines.h"
#include "core/ml/AiArchive.h"
#include "core/ml/AiWorker.h"

#include "third_party/whisper/whisper.h"
#include "third_party/whisper/ggml-backend.h"
#include "third_party/tinyasr/tinyasr.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <sched.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
constexpr int kRate = 16000;
int out = -1;

struct Problem { QString text; bool gpu = false; };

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
void stage(const char *name) { say({{QStringLiteral("stage"), QLatin1String(name)}}); }

// ---- the sound ---------------------------------------------------------------

void onPad(GstElement *, GstPad *pad, gpointer convert)     // the first sound, as GES takes it
{
    GstPad *sink = gst_element_get_static_pad(GST_ELEMENT(convert), "sink");
    if (!gst_pad_is_linked(sink)) gst_pad_link(pad, sink);
    gst_object_unref(sink);
}

std::vector<float> readSound(const QString &path)
{
    std::vector<float> all;
    GstElement *pipeline = gst_pipeline_new("speech");
    GstElement *src = gst_element_factory_make("uridecodebin", nullptr), *convert = gst_element_factory_make("audioconvert", nullptr),
               *rate = gst_element_factory_make("audioresample", nullptr), *sink = gst_element_factory_make("appsink", nullptr);
    if (!src || !convert || !rate || !sink) throw Problem{QStringLiteral("GStreamer's sound elements are missing.")};
    GstCaps *caps = gst_caps_new_empty_simple("audio/x-raw");       // no video decoder is opened
    g_object_set(src, "uri", QUrl::fromLocalFile(path).toEncoded().constData(), "caps", caps, "expose-all-streams", FALSE, nullptr);
    gst_caps_unref(caps);
    caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "F32LE", "layout", G_TYPE_STRING, "interleaved",
                               "rate", G_TYPE_INT, kRate, "channels", G_TYPE_INT, 1, nullptr);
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
            // (no sound at all: the end never reaches the sink, the bus has an error or the end)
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
            // every stream is known, none is sound
            if (!linked && gst_element_get_state(src, &state, nullptr, 0) == GST_STATE_CHANGE_SUCCESS && state >= GST_STATE_PAUSED) break;
            continue;
        }
        GstBuffer *buf = gst_sample_get_buffer(sample);
        GstMapInfo map;
        if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
            const guint64 t = gst_segment_to_stream_time(gst_sample_get_segment(sample), GST_FORMAT_TIME, GST_BUFFER_PTS(buf));
            size_t at = all.size();
            // a hole in the sound stays a hole; small rounding differences do not matter
            if (GST_CLOCK_TIME_IS_VALID(t)) {
                const size_t want = size_t(gst_util_uint64_scale(t, kRate, GST_SECOND));
                if (want > at + kRate / 50 && want < at + size_t(kRate) * 3600 * 12) at = want;
            }
            const size_t n = map.size / sizeof(float);
            all.resize(at + n, 0.f);
            memcpy(all.data() + at, map.data, n * sizeof(float));
            gst_buffer_unmap(buf, &map);
        }
        gst_sample_unref(sample);
        if (length <= 0) gst_element_query_duration(pipeline, GST_FORMAT_TIME, &length);
        // (reading is quick: the first 5 percent)
        const int p = length > 0 ? int(5.0 * double(all.size()) / kRate / (double(length) / GST_SECOND)) : 0;
        if (p > told) { told = p; say({{QStringLiteral("progress"), std::min(5, p) / 100.0}}); }
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    if (all.empty()) throw Problem{error.isEmpty() ? QStringLiteral("There is no sound in this file.") : QStringLiteral("The sound cannot be read: ") + error};
    return all;
}

// ---- whisper.cpp, loaded by hand -----------------------------------------------

struct Lib {
    void *whisper = nullptr, *ggml = nullptr;
    template <typename F> F *get(const char *name, F *) const
    {
        void *p = dlsym(whisper, name);
        if (!p) p = dlsym(ggml, name);
        if (!p) throw Problem{QStringLiteral("this whisper.cpp does not fit the program (%1)").arg(QLatin1String(name))};
        return reinterpret_cast<F *>(p);
    }
} lib;
#define W(name) lib.get(#name, static_cast<decltype(name) *>(nullptr))

void quiet(ggml_log_level level, const char *text, void *)
{
    static const bool all = getenv("GCS_SPEECH_DEBUG");
    if (all || level == GGML_LOG_LEVEL_ERROR || level == GGML_LOG_LEVEL_WARN) fputs(text, stderr);
}

void loadLibraries(const QString &dir, bool gpu)
{
    const auto open = [&dir](const char *name) {
        void *p = dlopen(QFile::encodeName(dir + QLatin1Char('/') + QLatin1String(name)).constData(), RTLD_NOW | RTLD_GLOBAL);
        if (!p) throw Problem{QStringLiteral("whisper.cpp cannot be loaded: ") + QString::fromLocal8Bit(dlerror())};
        return p;
    };
    open("libggml-base.so.1");
    lib.ggml = open("libggml.so.1");
    lib.whisper = open("libwhisper.so.1");
    W(whisper_log_set)(quiet, nullptr);
    // the processor's variants; the GPU part is in a folder of its own
    W(ggml_backend_load_all_from_path)(QFile::encodeName(dir).constData());
    if (gpu && !W(ggml_backend_load)(QFile::encodeName(dir + QStringLiteral("/gpu/libggml-vulkan.so")).constData()))
        throw Problem{QStringLiteral("the GPU part of whisper.cpp cannot be loaded"), true};
}

// The number whisper.cpp knows the chosen GPU by.
int gpuIndex(const QJsonObject &want, QString *name)
{
    const QString wanted = AiWorker::vulkanName(want);
    if (wanted.isEmpty()) throw Problem{QStringLiteral("Vulkan does not offer %1").arg(want.value(QLatin1String("gpuName")).toString()), true};
    int n = 0;
    for (size_t i = 0; i < W(ggml_backend_dev_count)(); ++i) {
        ggml_backend_dev_t d = W(ggml_backend_dev_get)(i);
        const auto type = W(ggml_backend_dev_type)(d);
        if (type != GGML_BACKEND_DEVICE_TYPE_GPU && type != GGML_BACKEND_DEVICE_TYPE_IGPU) continue;
        *name = QString::fromUtf8(W(ggml_backend_dev_description)(d));
        if (*name == wanted) return n;
        ++n;
    }
    throw Problem{QStringLiteral("whisper.cpp does not offer %1").arg(wanted), true};
}

// What the video memory allows. Beside the model the work needs about 1.7 GB
// when five ways of going on are followed at once, 1.3 GB with one (measured).
constexpr qint64 kWork = 1750000000, kWorkSmall = 1300000000;
struct Room { bool narrow = false, beams = true; };

Room roomFor(const QJsonObject &rq, const whisper_context_params &cp, const QString &device)
{
    Room r;
    const bool published = rq.contains(QLatin1String("vocabulary"));
    r.narrow = published && rq.value(QLatin1String("narrow")).toBool();
    if (!cp.use_gpu) return r;
    const qint64 whole = QFileInfo(rq.value(QLatin1String("model")).toString()).size(), small = whole * 17 / 32;    // 8-bit numbers with their scales
    for (size_t i = 0, n = 0; i < W(ggml_backend_dev_count)(); ++i) {
        ggml_backend_dev_t d = W(ggml_backend_dev_get)(i);
        const auto type = W(ggml_backend_dev_type)(d);
        if (type != GGML_BACKEND_DEVICE_TYPE_GPU && type != GGML_BACKEND_DEVICE_TYPE_IGPU) continue;
        if (int(n++) != cp.gpu_device) continue;
        size_t free = 0, total = 0;
        W(ggml_backend_dev_memory)(d, &free, &total);
        const qint64 have = qint64(free);
        if (total == 0) return r;
        if (!r.narrow && published && have < whole + kWork) {
            r.narrow = true;
            say({{QStringLiteral("note"), QStringLiteral("Loaded with 8-bit numbers: %1 has %2 GB of free memory, the whole model needs %3 GB.")
                  .arg(device, QString::number(double(free) / 1e9, 'f', 1), QString::number(double(whole + kWork) / 1e9, 'f', 1))}});
        }
        const qint64 size = r.narrow ? small : whole;
        r.beams = have >= size + kWork;
        fprintf(stderr, "Speech: %.1f GB free on the GPU, the model %.1f GB, %s\n", double(have) / 1e9, double(size) / 1e9, r.beams ? "five ways" : "one way");
        if (have < size + kWorkSmall)
            throw Problem{QStringLiteral("%1 has only %2 GB of free memory, this model needs %3 GB.")
                          .arg(device, QString::number(double(free) / 1e9, 'f', 1), QString::number(double(size + kWorkSmall) / 1e9, 'f', 1)), true};
    }
    return r;
}

// The author's own file, straight from it.
whisper_context *openPublished(const QJsonObject &rq, const whisper_context_params &cp, bool narrow)
{
    const QString model = rq.value(QLatin1String("model")).toString();
    SafetensorsModel::Narrowing how;
    if (narrow) {
        how.ftype = GGML_FTYPE_MOSTLY_Q8_0;
        how.type = GGML_TYPE_Q8_0;
        how.bytesPerNumber = double(W(ggml_row_size)(GGML_TYPE_Q8_0, 32)) / 32;
        auto *quantize = W(ggml_quantize_chunk);
        how.run = [quantize](const float *in, void *out, qint64 rows, qint64 perRow) { return quantize(GGML_TYPE_Q8_0, in, out, 0, rows, perRow, nullptr); };
        W(ggml_quantize_init)(GGML_TYPE_Q8_0);
    }
    SafetensorsModel m;
    QString error;
    if (!m.open(model, rq.value(QLatin1String("vocabulary")).toString(), how, &error)) throw Problem{error};
    whisper_model_loader loader;
    loader.context = &m;
    loader.read = [](void *c, void *to, size_t n) { return static_cast<SafetensorsModel *>(c)->read(to, n); };
    loader.eof = [](void *c) { return static_cast<SafetensorsModel *>(c)->atEnd(); };
    loader.close = [](void *) {};
    return W(whisper_init_with_params)(&loader, cp);
}

struct Piece { size_t from, to; };      // samples

std::vector<Piece> findSpeech(const std::vector<float> &sound, const QString &vadFile, int threads)
{
    auto cp = W(whisper_vad_default_context_params)();
    cp.n_threads = std::min(threads, 4);
    cp.use_gpu = false;
    whisper_vad_context *v = W(whisper_vad_init_from_file_with_params)(QFile::encodeName(vadFile).constData(), cp);
    if (!v) throw Problem{QStringLiteral("the speech finder's file cannot be loaded")};
    auto p = W(whisper_vad_default_params)();
    p.threshold = 0.35f;            // rather too much than a lost sentence
    p.min_silence_duration_ms = 300;
    p.max_speech_duration_s = 27;
    p.speech_pad_ms = 200;
    std::vector<Piece> out;
    // An hour at a time keeps the sample counts far from an int's end.
    const size_t step = size_t(kRate) * 3600;
    for (size_t base = 0; base < sound.size(); base += step) {
        const size_t n = std::min(step, sound.size() - base);
        whisper_vad_segments *s = W(whisper_vad_segments_from_samples)(v, p, sound.data() + base, int(n));
        if (!s) throw Problem{QStringLiteral("the speech finder failed")};
        for (int i = 0; i < W(whisper_vad_segments_n_segments)(s); ++i) {
            // hundredths of a second
            const size_t a = base + std::min(n, size_t(std::max(0.f, W(whisper_vad_segments_get_segment_t0)(s, i)) * kRate / 100)),
                         b = base + std::min(n, size_t(std::max(0.f, W(whisper_vad_segments_get_segment_t1)(s, i)) * kRate / 100));
            if (b <= a) continue;
            // as much together as fits into one look of the model: it needs the context
            if (!out.empty() && b - out.back().from <= size_t(28 * kRate) && a <= out.back().to + 3 * kRate) out.back().to = std::max(out.back().to, b);
            else out.push_back({a, b});
        }
        W(whisper_vad_free_segments)(s);
    }
    W(whisper_vad_free)(v);
    return out;
}

QList<SpeechWord> wordsOf(whisper_context *ctx, double from, double to)
{
    struct Raw { QByteArray bytes; double start, last; };
    std::vector<Raw> raw;
    const whisper_token special = W(whisper_token_eot)(ctx);
    for (int s = 0; s < W(whisper_full_n_segments)(ctx); ++s)
        for (int i = 0; i < W(whisper_full_n_tokens)(ctx, s); ++i) {
            const whisper_token_data d = W(whisper_full_get_token_data)(ctx, s, i);
            if (d.id >= special) continue;
            const QByteArray text = W(whisper_full_get_token_text)(ctx, s, i);
            const double t = from + double(d.t_dtw >= 0 ? d.t_dtw : W(whisper_full_get_segment_t0)(ctx, s)) / 100;
            // (Chinese, Japanese ... have no spaces: a sign starts a word)
            const bool wide = quint8(text.isEmpty() ? 0 : text[0]) >= 0xE3 && quint8(text[0]) <= 0xED;
            if (raw.empty() || text.startsWith(' ') || (i == 0 && s > 0) || wide) raw.push_back({text, t, t});
            else { raw.back().bytes += text; raw.back().last = t; }
        }
    QList<SpeechWord> out;
    for (const Raw &r : raw) {
        const QString text = QString::fromUtf8(r.bytes).simplified();
        // a dash alone marks a new speaker, "♪" music
        if (std::none_of(text.begin(), text.end(), [](QChar c) { return c.isLetterOrNumber() || c.isSurrogate(); })) {
            if (!out.isEmpty() && text != QLatin1String("-") && text.size() == 1 && text[0].isPunct() && text[0] != QChar(0x2013)) out.last().text += text;
            continue;
        }
        SpeechWord w{text, std::clamp(r.start, from, to), 0};
        // the last piece's time is where it is said; the sound of it goes on a little
        w.end = std::min(to, std::max(r.last, w.start) + 0.35);
        if (!out.isEmpty()) {
            if (w.start < out.last().start) w.start = out.last().start;
            out.last().end = std::min(out.last().end, w.start);
        }
        out << w;
    }
    return out;
}

// What is followed by a pause or ends a sentence is final; the rest waits for more.
void sendLines(QList<SpeechWord> *words, bool all)
{
    qsizetype n = all ? words->size() : 0;
    for (qsizetype i = words->size() - 1; i > 0 && n == 0; --i)
        if (words->at(i).start - words->at(i - 1).end > 0.7) n = i;
    if (n == 0) return;
    QJsonArray l;
    for (const SpeechLine &x : SpeechLines::make(words->mid(0, n)))
        l.append(QJsonObject{{QStringLiteral("s"), x.start}, {QStringLiteral("e"), x.end}, {QStringLiteral("text"), x.text}});
    words->remove(0, n);
    if (!l.isEmpty()) say({{QStringLiteral("lines"), l}});
}

// TinyASR: on the processor only, a language pack of its own, and it finds the speech itself.
void recogniseTiny(const QJsonObject &rq, const std::vector<float> &sound, bool test, int threads)
{
    const auto str = [&rq](const char *k) { return rq.value(QLatin1String(k)).toString(); };
    lib.whisper = lib.ggml = dlopen(QFile::encodeName(str("libs") + QStringLiteral("/libtinyasr.so")).constData(), RTLD_NOW);
    if (!lib.whisper) throw Problem{QStringLiteral("TinyASR cannot be loaded: ") + QString::fromLocal8Bit(dlerror())};
    const auto unpack = [&str](const char *k) {
        QString error;
        const QByteArray b = AiArchive::gunzip(str(k), 256ll << 20, &error);
        if (b.isEmpty()) throw Problem{QStringLiteral("the language pack cannot be read: ") + error};
        return b;
    };
    char err[512] = "";
    tinyasr_models *m;
    {
        const QByteArray asr = unpack("model"), vad = unpack("vad");
        m = W(tinyasr_load)(reinterpret_cast<const uint8_t *>(asr.constData()), size_t(asr.size()),
                            reinterpret_cast<const uint8_t *>(vad.constData()), size_t(vad.size()), err, sizeof err);
    }
    if (!m) throw Problem{QStringLiteral("the language pack cannot be loaded: ") + QString::fromUtf8(err)};
    W(tinyasr_set_threads)(m, uint32_t(std::min(threads, 8)));
    QElapsedTimer clock;
    clock.start();
    const QString language = str("language");
    tinyasr_file *f = W(tinyasr_file_new)(m, language.toUtf8().constData(), 0, err, sizeof err);
    if (!f) throw Problem{QStringLiteral("the language pack does not do this: ") + QString::fromUtf8(err)};
    if (!test) { stage("speech"); say({{QStringLiteral("language"), language}}); }
    QList<SpeechWord> words;
    const double seconds = double(sound.size()) / kRate;
    const auto drain = [&] {
        while (const char *json = W(tinyasr_file_next)(f)) {
            for (const QJsonValue &v : QJsonDocument::fromJson(QByteArray(json)).array()) {
                SpeechWord w{v[QLatin1String("text")].toString().simplified(), v[QLatin1String("start")].toDouble(),
                             std::min(seconds, v[QLatin1String("end")].toDouble()), v[QLatin1String("join")].toBool()};
                if (!w.text.isEmpty()) words << w;
            }
            if (test) continue;
            sendLines(&words, words.size() > 200);
            say({{QStringLiteral("progress"), 0.05 + 0.95 * std::clamp(double(W(tinyasr_file_position)(f)) / seconds, 0.0, 1.0)}});
        }
    };
    const size_t step = size_t(kRate) * 10;
    for (size_t at = 0; at < sound.size(); at += step) { W(tinyasr_file_push)(f, sound.data() + at, std::min(step, sound.size() - at)); drain(); }
    W(tinyasr_file_finish)(f);
    drain();
    if (!test) sendLines(&words, true);
    say({{QStringLiteral("done"), true}, {QStringLiteral("device"), QStringLiteral("CPU")}, {QStringLiteral("ms"), double(clock.nsecsElapsed()) / 1e6}});
}

void recognise(const QJsonObject &rq)
{
    const auto str = [&rq](const char *k) { return rq.value(QLatin1String(k)).toString(); };
    const bool gpu = rq.contains(QLatin1String("gpu")), test = rq.value(QLatin1String("test")).toBool();
    cpu_set_t set;
    const int threads = std::max(1, (sched_getaffinity(0, sizeof set, &set) == 0 ? CPU_COUNT(&set) : 2) / 2);

    std::vector<float> sound(size_t(kRate) * 2, 0.f);
    if (!test) {
        stage("sound");
        gst_init(nullptr, nullptr);
        sound = readSound(str("media"));
    }
    stage("model");
    if (str("engine") == QLatin1String("tinyasr")) return recogniseTiny(rq, sound, test, threads);
    loadLibraries(str("libs"), gpu);
    std::vector<Piece> pieces;
    if (test) pieces.push_back({0, sound.size()});
    else pieces = findSpeech(sound, str("vad"), threads);

    QString device = QStringLiteral("CPU");
    double ms = 0;
    if (!pieces.empty()) {
        auto cp = W(whisper_context_default_params)();
        cp.use_gpu = gpu;
        cp.flash_attn = false;      // the word times need the plain attention
        if (gpu) cp.gpu_device = gpuIndex(rq.value(QLatin1String("gpu")).toObject(), &device);
        const QString heads = str("heads");
        cp.dtw_token_timestamps = !heads.isEmpty();
        cp.dtw_aheads_preset = heads == QLatin1String("small") ? WHISPER_AHEADS_SMALL
                             : heads == QLatin1String("large-v3-turbo") ? WHISPER_AHEADS_LARGE_V3_TURBO : WHISPER_AHEADS_LARGE_V3;
        const Room room = roomFor(rq, cp, device);
        whisper_context *ctx = rq.contains(QLatin1String("vocabulary")) ? openPublished(rq, cp, room.narrow)
                             : W(whisper_init_from_file_with_params)(QFile::encodeName(str("model")).constData(), cp);
        if (!ctx) throw Problem{gpu ? QStringLiteral("the model could not be loaded on the GPU (not enough free video memory?)")
                                    : QStringLiteral("the model cannot be loaded"), gpu};
        const int kind = W(whisper_model_ftype)(ctx) % 1000;        // (the thousands: the version of the packing)
        const int bits = kind == GGML_FTYPE_ALL_F32 ? 32 : kind == GGML_FTYPE_MOSTLY_F16 ? 16 : kind == GGML_FTYPE_MOSTLY_Q8_0 ? 8
                         : kind == GGML_FTYPE_MOSTLY_Q5_0 || kind == GGML_FTYPE_MOSTLY_Q5_1 ? 5
                         : kind == GGML_FTYPE_MOSTLY_Q4_0 || kind == GGML_FTYPE_MOSTLY_Q4_1 ? 4 : 0;
        if (bits) say({{QStringLiteral("bits"), bits}});
        QElapsedTimer clock;
        clock.start();
        if (!test) stage("speech");

        QByteArray language = str("language").toUtf8();
        if (language.isEmpty() && !test) {
            // from the first half minute of speech, wherever that is
            std::vector<float> first;
            for (const Piece &p : pieces) {
                first.insert(first.end(), sound.begin() + long(p.from), sound.begin() + long(p.to));
                if (first.size() >= size_t(30 * kRate)) break;
            }
            first.resize(size_t(30 * kRate), 0.f);
            const int id = W(whisper_pcm_to_mel)(ctx, first.data(), int(first.size()), threads) == 0
                           ? W(whisper_lang_auto_detect)(ctx, 0, threads, nullptr) : -1;
            if (id < 0) throw Problem{QStringLiteral("the language could not be recognised"), gpu};
            language = W(whisper_lang_str)(id);
        }
        if (language.isEmpty()) language = "en";
        if (!test) say({{QStringLiteral("language"), QString::fromLatin1(language)}});

        size_t speech = 0, done = 0;
        for (const Piece &p : pieces) speech += p.to - p.from;
        QList<SpeechWord> words;
        for (size_t i = 0; i < pieces.size(); ++i) {
            const Piece &p = pieces[i];
            std::vector<float> part(sound.begin() + long(p.from), sound.begin() + long(p.to));
            part.resize(std::max(part.size() + kRate / 2, size_t(kRate) * 3 / 2), 0.f);
            auto fp = W(whisper_full_default_params)(test || !room.beams ? WHISPER_SAMPLING_GREEDY : WHISPER_SAMPLING_BEAM_SEARCH);
            fp.n_threads = threads;
            fp.beam_search.beam_size = 5;
            fp.greedy.best_of = 1;
            fp.language = language.constData();
            fp.no_context = true;
            // (these were trained without time stamps: asked for them they stumble)
            fp.no_timestamps = rq.contains(QLatin1String("vocabulary"));
            fp.print_progress = fp.print_realtime = fp.print_timestamps = fp.print_special = false;
            fp.suppress_nst = true;
            if (W(whisper_full)(ctx, fp, part.data(), int(part.size())) != 0) throw Problem{QStringLiteral("the recognition failed"), gpu};
            done += p.to - p.from;
            if (test) break;
            words += wordsOf(ctx, double(p.from) / kRate, double(p.to) / kRate);
            // What a pause follows is final; the rest waits for the next piece.
            const bool last = i + 1 == pieces.size();
            if (last || double(pieces[i + 1].from) / kRate - double(p.to) / kRate > 0.7 || words.size() > 60) {
                QJsonArray l;
                for (const SpeechLine &x : SpeechLines::make(words))
                    l.append(QJsonObject{{QStringLiteral("s"), x.start}, {QStringLiteral("e"), x.end}, {QStringLiteral("text"), x.text}});
                words.clear();
                if (!l.isEmpty()) say({{QStringLiteral("lines"), l}});
            }
            say({{QStringLiteral("progress"), 0.05 + 0.95 * double(done) / double(speech)}});
        }
        ms = double(clock.nsecsElapsed()) / 1e6;
        W(whisper_print_timings)(ctx);
        W(whisper_free)(ctx);
    }
    say({{QStringLiteral("done"), true}, {QStringLiteral("device"), device}, {QStringLiteral("ms"), ms}});
}
}

int SpeechWorker::run(int, char **)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    setpriority(PRIO_PROCESS, 0, 10);
    if (FILE *f = fopen("/proc/self/oom_score_adj", "w")) { fputs("500", f); fclose(f); }
    out = dup(STDOUT_FILENO);
    dup2(STDERR_FILENO, STDOUT_FILENO);

    QByteArray line;
    for (char c; ::read(STDIN_FILENO, &c, 1) == 1 && c != '\n';) line += c;
    const QJsonObject rq = QJsonDocument::fromJson(line).object();
    if (rq.isEmpty()) return 2;
    std::thread([] { char c; while (::read(STDIN_FILENO, &c, 1) > 0 || errno == EINTR) {} _exit(0); }).detach();
    try {
        recognise(rq);
    } catch (const Problem &p) {
        say({{QStringLiteral("error"), p.text}, {QStringLiteral("gpu"), p.gpu}});
    } catch (const std::bad_alloc &) {
        say({{QStringLiteral("error"), QStringLiteral("not enough memory")}, {QStringLiteral("gpu"), false}});
    }
    _exit(0);       // (the drivers' own clean-up at exit is not worth a crash)
}
