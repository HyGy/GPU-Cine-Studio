#include "SafetensorsModel.h"

#include <QFloat16>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <thread>

namespace {
void add(QByteArray &b, qint32 v) { v = qToLittleEndian(v); b.append(reinterpret_cast<const char *>(&v), 4); }

// Hugging Face's name of a table -> whisper.cpp's, "" = not needed
QByteArray nameOf(const QString &name)
{
    static const QHash<QString, QString> whole{
        {QStringLiteral("encoder.layer_norm.bias"), QStringLiteral("encoder.ln_post.bias")},
        {QStringLiteral("encoder.layer_norm.weight"), QStringLiteral("encoder.ln_post.weight")},
        {QStringLiteral("encoder.embed_positions.weight"), QStringLiteral("encoder.positional_embedding")},
        {QStringLiteral("decoder.layer_norm.bias"), QStringLiteral("decoder.ln.bias")},
        {QStringLiteral("decoder.layer_norm.weight"), QStringLiteral("decoder.ln.weight")},
        {QStringLiteral("decoder.embed_positions.weight"), QStringLiteral("decoder.positional_embedding")},
        {QStringLiteral("decoder.embed_tokens.weight"), QStringLiteral("decoder.token_embedding.weight")}};
    static const QHash<QString, QString> parts{
        {QStringLiteral("self_attn.k_proj"), QStringLiteral("attn.key")}, {QStringLiteral("self_attn.q_proj"), QStringLiteral("attn.query")},
        {QStringLiteral("self_attn.v_proj"), QStringLiteral("attn.value")}, {QStringLiteral("self_attn.out_proj"), QStringLiteral("attn.out")},
        {QStringLiteral("self_attn_layer_norm"), QStringLiteral("attn_ln")},
        {QStringLiteral("encoder_attn.k_proj"), QStringLiteral("cross_attn.key")}, {QStringLiteral("encoder_attn.q_proj"), QStringLiteral("cross_attn.query")},
        {QStringLiteral("encoder_attn.v_proj"), QStringLiteral("cross_attn.value")}, {QStringLiteral("encoder_attn.out_proj"), QStringLiteral("cross_attn.out")},
        {QStringLiteral("encoder_attn_layer_norm"), QStringLiteral("cross_attn_ln")},
        {QStringLiteral("fc1"), QStringLiteral("mlp.0")}, {QStringLiteral("fc2"), QStringLiteral("mlp.2")}, {QStringLiteral("final_layer_norm"), QStringLiteral("mlp_ln")}};
    if (!name.startsWith(QLatin1String("model."))) return {};       // proj_out: the same as embed_tokens
    const QString n = name.mid(6);
    const QStringList p = n.split(QLatin1Char('.'));
    if (p.size() >= 5 && p[1] == QLatin1String("layers"))
        return (p[0] + QStringLiteral(".blocks.") + p[2] + QLatin1Char('.') + parts.value(p.mid(3, p.size() - 4).join(QLatin1Char('.'))) + QLatin1Char('.') + p.last()).toUtf8();
    return whole.value(n, n).toUtf8();
}

// The words, in the order of their numbers, as bytes (GPT-2's way of writing bytes as letters).
QList<QByteArray> words(const QByteArray &json)
{
    QHash<char16_t, char> byteOf;
    int other = 0;
    for (int b = 0; b < 256; ++b) {
        const bool itself = (b >= '!' && b <= '~') || (b >= 0xA1 && b <= 0xAC) || (b >= 0xAE && b <= 0xFF);
        byteOf.insert(char16_t(itself ? b : 256 + other++), char(b));
    }
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    QList<QByteArray> out(o.size());
    QList<bool> there(o.size(), false);
    for (auto it = o.begin(); it != o.end(); ++it) {
        const int i = it.value().toInt(-1);
        if (i < 0 || i >= out.size() || there[i]) return {};
        there[i] = true;
        const QString key = it.key();
        for (QChar c : key) {
            const auto b = byteOf.constFind(c.unicode());
            if (b == byteOf.cend()) return {};
            out[i].append(*b);
        }
    }
    return out;
}
}

bool SafetensorsModel::open(const QString &model, const QString &vocabulary, const Narrowing &narrow, QString *error)
{
    const auto fail = [error](const QString &why) { *error = why; return false; };
    m_narrow = narrow;
    m_file.setFileName(model);
    if (!m_file.open(QIODevice::ReadOnly) || m_file.size() < 8) return fail(QStringLiteral("the model cannot be read"));
    const uchar *all = m_file.map(0, m_file.size());
    if (!all) return fail(QStringLiteral("the model cannot be read into the memory"));
    const quint64 headerSize = qFromLittleEndian<quint64>(all);
    if (headerSize > 64 * 1024 * 1024 || qint64(headerSize) + 8 > m_file.size()) return fail(QStringLiteral("the model file is damaged"));
    const QJsonObject header = QJsonDocument::fromJson(QByteArray(reinterpret_cast<const char *>(all) + 8, qsizetype(headerSize))).object();
    const uchar *data = all + 8 + headerSize;
    const qint64 dataSize = m_file.size() - 8 - qint64(headerSize);

    struct Table { QByteArray name; QList<qint64> shape; qint64 from = 0, numbers = 1; bool half = true; };
    QList<Table> tables;
    int audioLayers = 0, textLayers = 0;
    qint64 state = 0, vocabSize = 0, textContext = 0, audioContext = 0, mels = 0;
    for (auto it = header.begin(); it != header.end(); ++it) {
        if (it.key() == QLatin1String("__metadata__")) continue;
        Table t;
        t.name = nameOf(it.key());
        if (t.name.isEmpty()) continue;
        const QJsonObject o = it.value().toObject();
        const QString type = o.value(QLatin1String("dtype")).toString();
        t.half = type == QLatin1String("F16");
        if (!t.half && type != QLatin1String("F32")) return fail(QStringLiteral("unknown numbers in the model: ") + type);
        const QJsonArray shape = o.value(QLatin1String("shape")).toArray(), at = o.value(QLatin1String("data_offsets")).toArray();
        for (const QJsonValue &v : shape) {
            const qint64 n = v.toInteger();
            if (n <= 0 || n > 1000000 || t.numbers > (qint64(1) << 34) / n) return fail(QStringLiteral("the model file is damaged"));
            t.shape << n;
            t.numbers *= n;
        }
        t.from = at.at(0).toInteger(-1);
        const qint64 bytes = t.numbers * (t.half ? 2 : 4);
        if (t.shape.isEmpty() || t.shape.size() > 3 || t.from < 0 || t.from > dataSize - bytes || at.at(1).toInteger() - t.from != bytes)
            return fail(QStringLiteral("the model file is damaged"));
        const QList<QByteArray> p = t.name.split('.');
        if (p.size() > 2 && p[1] == "blocks") (p[0] == "encoder" ? audioLayers : textLayers) = std::max(p[0] == "encoder" ? audioLayers : textLayers, p[2].toInt() + 1);
        if (t.name == "decoder.token_embedding.weight") { vocabSize = t.shape.first(); state = t.shape.last(); }
        if (t.name == "decoder.positional_embedding") textContext = t.shape.first();
        if (t.name == "encoder.positional_embedding") audioContext = t.shape.first();
        if (t.name == "encoder.conv1.weight" && t.shape.size() == 3) mels = t.shape[1];
        m_numberBytes += bytes;
        tables << t;
    }
    if (mels != 128 || state <= 0 || state % 64 || !audioLayers || !textLayers || audioContext <= 0 || textContext <= 0)
        return fail(QStringLiteral("this is not a Whisper large v3 kind of model"));

    QFile v(vocabulary), mel(QStringLiteral(":/speech/mel128.bin"));
    const QList<QByteArray> list = v.open(QIODevice::ReadOnly) ? words(v.readAll()) : QList<QByteArray>();
    if (list.isEmpty() || list.size() > vocabSize) return fail(QStringLiteral("the model's list of words cannot be read"));
    const QByteArray filters = mel.open(QIODevice::ReadOnly) ? mel.readAll() : QByteArray();
    if (filters.size() != 128 * 201 * 4) return fail(QStringLiteral("the sound filters are missing from the program"));

    QByteArray head;
    for (qint64 n : {qint64(0x67676d6c), vocabSize, audioContext, state, state / 64, qint64(audioLayers), textContext, state, state / 64, qint64(textLayers), mels,
                     qint64(narrow.run ? 2000 + narrow.ftype : 1), mels, qint64(201)}) add(head, qint32(n));
    head += filters;
    add(head, qint32(list.size()));
    for (const QByteArray &w : list) { add(head, qint32(w.size())); head += w; }
    m_chunks.push_back({Bytes, head});

    for (const Table &t : std::as_const(tables)) {
        const bool bias = t.name == "encoder.conv1.bias" || t.name == "encoder.conv2.bias";
        QList<qint64> shape = t.shape;
        if (bias) shape << 1;
        const bool wide = t.shape.size() < 2 || t.name.endsWith("positional_embedding");
        Chunk c;
        c.data = data + t.from;
        c.numbers = t.numbers;
        c.rowNumbers = shape.last();
        c.half = t.half;
        c.kind = wide ? Wide : narrow.run && shape.size() == 2 ? Narrowed : Mapped;
        if (c.kind == Mapped && !t.half) return fail(QStringLiteral("the model has 32-bit tables"));
        QByteArray h;
        add(h, qint32(shape.size()));
        add(h, qint32(t.name.size()));
        add(h, c.kind == Wide ? 0 : c.kind == Mapped ? 1 : narrow.type);
        for (qsizetype i = shape.size(); i-- > 0;) add(h, qint32(shape[i]));
        m_chunks.push_back({Bytes, h + t.name});
        m_chunks.push_back(c);
    }
    return true;
}

QByteArray SafetensorsModel::make(const Chunk &c) const
{
    const auto widen = [&c](qint64 from, qint64 n, float *out) {
        if (c.half) qFloatFromFloat16(out, reinterpret_cast<const qfloat16 *>(c.data) + from, n);
        else memcpy(out, c.data + from * 4, size_t(n) * 4);
    };
    if (c.kind == Wide) {
        QByteArray out(c.numbers * 4, Qt::Uninitialized);
        widen(0, c.numbers, reinterpret_cast<float *>(out.data()));
        return out;
    }
    const qint64 rows = c.numbers / c.rowNumbers, rowBytes = qint64(double(c.rowNumbers) * m_narrow.bytesPerNumber + 0.5);
    QByteArray out(rows * rowBytes, Qt::Uninitialized);
    char *to = out.data();
    const qint64 parts = std::clamp<qint64>(std::thread::hardware_concurrency() / 2, 1, 8);
    std::vector<std::thread> work;
    for (qint64 p = 0; p < parts; ++p)
        work.emplace_back([&, p] {
            const qint64 a = rows * p / parts, n = rows * (p + 1) / parts - a;
            std::vector<float> numbers(size_t(n * c.rowNumbers));
            widen(a * c.rowNumbers, n * c.rowNumbers, numbers.data());
            m_narrow.run(numbers.data(), to + a * rowBytes, n, c.rowNumbers);
        });
    for (std::thread &t : work) t.join();
    return out;
}

size_t SafetensorsModel::read(void *out, size_t n)
{
    size_t done = 0;
    while (done < n && !atEnd()) {
        const Chunk &c = m_chunks[m_chunk];
        if (!m_made && (c.kind == Wide || c.kind == Narrowed)) m_now = make(c);
        m_made = true;
        const char *from = c.kind == Bytes ? c.bytes.constData() : c.kind == Mapped ? reinterpret_cast<const char *>(c.data) : m_now.constData();
        const qint64 size = c.kind == Bytes ? c.bytes.size() : c.kind == Mapped ? c.numbers * 2 : m_now.size();
        const size_t take = std::min(n - done, size_t(size - m_at));
        memcpy(static_cast<char *>(out) + done, from + m_at, take);
        done += take;
        m_at += qint64(take);
        if (m_at >= size) { ++m_chunk; m_at = 0; m_made = false; m_now.clear(); }
    }
    return done;
}
