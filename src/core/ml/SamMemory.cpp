#include "SamMemory.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int kWide = 256, kSmall = 64, kMemories = 7, kPointers = 16;      // of every model of the family
constexpr qsizetype F = sizeof(float);
// memory.bin: the ages of a memory (7 x 64), "no memory" (256), its position (256), "no object" (256)
constexpr int kNoMemory = 448, kNoObject = 960, kMemoryTable = 1216;
constexpr int kTimesTable = kSmall + kSmall * kWide;                        // pointer_times.bin: bias, weights

const float *floats(const QByteArray &b) { return reinterpret_cast<const float *>(b.constData()); }
float *floats(QByteArray &b) { return reinterpret_cast<float *>(b.data()); }
QByteArray bytesOf(const std::vector<float> &v) { return QByteArray(reinterpret_cast<const char *>(v.data()), qsizetype(v.size()) * F); }
AiTensor tensor(const char *name, const QList<qint64> &shape, const QByteArray &data) { return {QString::fromLatin1(name), QStringLiteral("f32"), shape, data}; }

// [1, 256, h, w] <-> [h * w, 1, 256]
QByteArray turned(const QByteArray &from, qsizetype rows, qsizetype columns)
{
    QByteArray out(from.size(), Qt::Uninitialized);
    const float *s = floats(from);
    float *d = floats(out);
    for (qsizetype r = 0; r < rows; ++r) for (qsizetype c = 0; c < columns; ++c) d[c * rows + r] = s[r * columns + c];
    return out;
}

} // namespace

QString SamMemory::problem(const Look &l)
{
    if (l.size < 16 || l.size > 4096 || l.memory.size() != kMemoryTable * F || l.times.size() != kTimesTable * F)
        return QStringLiteral("the model's tables do not fit this program");
    return {};
}

SamMemory::Eyes SamMemory::look(const QByteArray &rgb)
{
    const qsizetype n = m_look.size, all = n * n;
    std::vector<float> x(size_t(all) * 3);
    const uchar *s = reinterpret_cast<const uchar *>(rgb.constData());
    for (int c = 0; c < 3; ++c) {
        float v[256];
        for (int i = 0; i < 256; ++i) v[i] = (float(i) / 255 - m_look.mean[c]) / m_look.dev[c];
        float *o = x.data() + c * all;
        for (qsizetype i = 0; i < all; ++i) o[i] = v[s[i * 3 + c]];
    }
    const QList<AiTensor> r = m_run(QStringLiteral("vision_encoder.onnx"), {tensor("pixel_values", {1, 3, n, n}, bytesOf(x))},
                                    {QStringLiteral("feats0"), QStringLiteral("feats1"), QStringLiteral("feats2"), QStringLiteral("pos2")});
    return {r[0], r[1], r[2], r[3]};
}

void SamMemory::start(const QByteArray &rgb, const QByteArray &mask)
{
    m_memories.clear();
    m_pointers.clear();
    m_at = 0;
    const int n = m_look.size;
    std::vector<float> given(size_t(n) * size_t(n));
    int x0 = n, y0 = n, x1 = 0, y1 = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const bool in = uchar(mask[qsizetype(y) * n + x]) > 127;
            given[size_t(y) * size_t(n) + size_t(x)] = in ? 10.f : -10.f;
            if (in) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
        }
    if (x1 < x0) { x0 = y0 = 0; x1 = y1 = n - 1; }
    Eyes e = look(rgb);
    // the object's pointer: asked for with a frame around the mask
    AiTensor alone = e.f2;
    const qsizetype each = alone.data.size() / (kWide * F);
    const float *none = floats(m_look.memory) + kNoMemory;
    float *v = floats(alone.data);
    for (int c = 0; c < kWide; ++c) for (qsizetype i = 0; i < each; ++i) v[c * each + i] += none[c];
    const std::vector<float> at{float(x0), float(y0), float(x1), float(y1)};
    const qint32 corners[2] = {2, 3};
    const QList<AiTensor> r = m_run(QStringLiteral("mask_decoder.onnx"),
        {e.f0, e.f1, alone, tensor("input_points", {1, 1, 2, 2}, bytesOf(at)),
         {QStringLiteral("input_labels"), QStringLiteral("i32"), {1, 1, 2}, QByteArray(reinterpret_cast<const char *>(corners), sizeof corners)}},
        {QStringLiteral("object_pointer"), QStringLiteral("object_score_logits")});
    remember(e.f2, std::move(given), std::max(1.f, floats(r[1].data)[0]), r[0].data.first(kWide * F), true);
}

SamMemory::Seen SamMemory::next(const QByteArray &rgb)
{
    const Eyes e = look(rgb);
    const qint64 n = m_look.size, places = e.f2.data.size() / (kWide * F);

    // the memories: of the first picture, then from the oldest to the newest, each with its age
    QByteArray tokens, positions;
    const auto add = [&](int picture, int age) {
        const auto m = m_memories.find(picture);
        if (m == m_memories.end()) return;
        tokens += m->second.tokens;
        QByteArray p = m->second.positions;
        float *v = floats(p);
        const float *a = floats(m_look.memory) + age * kSmall;
        for (qsizetype i = 0; i < p.size() / F; ++i) v[i] += a[i % kSmall];
        positions += p;
    };
    add(0, kMemories - 1);
    for (int k = kMemories - 1; k > 0; --k) if (m_at - k > 0) add(m_at - k, k - 1);

    // the pointers, each as four pieces, with how long ago it was
    QByteArray pointers, ages;
    const auto point = [&](int picture) {
        const auto p = m_pointers.find(picture);
        if (p == m_pointers.end()) return;
        pointers += p->second;
        const double t = double(m_at - picture) / (kPointers - 1);
        float wave[kWide];
        for (int k = 0; k < kWide / 2; ++k) {
            const double at = t / std::pow(10000.0, 2.0 * (k / 2) / (kWide / 2));
            wave[k] = float(std::sin(at));
            wave[k + kWide / 2] = float(std::cos(at));
        }
        const float *bias = floats(m_look.times), *weight = bias + kSmall;
        std::vector<float> row(kSmall);
        for (int o = 0; o < kSmall; ++o) {
            double sum = bias[o];
            for (int i = 0; i < kWide; ++i) sum += double(weight[o * kWide + i]) * wave[i];
            row[size_t(o)] = float(sum);
        }
        for (int i = 0; i < kWide / kSmall; ++i) ages += bytesOf(row);
    };
    point(0);
    for (int k = 1; k < kPointers; ++k) if (m_at - k > 0) point(m_at - k);

    const qint64 many = tokens.size() / (kSmall * F), few = pointers.size() / (kSmall * F);
    AiTensor known = e.f2;
    const QList<AiTensor> with = m_run(QStringLiteral("memory_attention.onnx"),
        {tensor("current_vision_features", {places, 1, kWide}, turned(e.f2.data, kWide, places)),
         tensor("current_vision_position_embeddings", {places, 1, kWide}, turned(e.pos.data, kWide, places)),
         tensor("spatial_memory", {many, 1, kSmall}, tokens), tensor("spatial_memory_position_embeddings", {many, 1, kSmall}, positions),
         tensor("pointer_memory", {few, 1, kSmall}, pointers), tensor("pointer_memory_position_embeddings", {few, 1, kSmall}, ages)},
        {QStringLiteral("conditioned_features")});
    known.data = turned(with[0].data, places, kWide);

    const qint32 nothing = -1;
    const QList<AiTensor> r = m_run(QStringLiteral("mask_decoder.onnx"),
        {e.f0, e.f1, known, tensor("input_points", {1, 1, 1, 2}, QByteArray(2 * F, '\0')),
         {QStringLiteral("input_labels"), QStringLiteral("i32"), {1, 1, 1}, QByteArray(reinterpret_cast<const char *>(&nothing), sizeof nothing)}},
        {QStringLiteral("high_res_masks"), QStringLiteral("object_pointer"), QStringLiteral("object_score_logits")});
    Seen s;
    s.score = floats(r[2].data)[0];
    std::vector<float> mask(floats(r[0].data), floats(r[0].data) + n * n);
    if (!(s.score > 0)) std::fill(mask.begin(), mask.end(), -1024.f);
    s.mask.resize(n * n);
    for (qsizetype i = 0; i < n * n; ++i)
        s.mask[i] = char(uchar(std::lround(255 / (1 + std::exp(-std::clamp(mask[size_t(i)], -30.f, 30.f))))));
    remember(e.f2, std::move(mask), s.score, r[1].data.first(kWide * F), false);
    return s;
}

void SamMemory::remember(const AiTensor &feats, std::vector<float> mask, float score, QByteArray pointer, bool first)
{
    const qint64 n = m_look.size;
    if (!(score > 0)) pointer = QByteArray(m_look.memory.constData() + kNoObject * F, kWide * F);
    AiTensor f = feats;
    f.name = QStringLiteral("vision_features");
    const QList<AiTensor> r = m_run(QStringLiteral("memory_encoder.onnx"),
        {f, tensor("pred_masks_high_res", {1, 1, n, n}, bytesOf(mask)), tensor("object_score_logits", {1, 1}, bytesOf({score})),
         {QStringLiteral("is_mask_from_pts"), QStringLiteral("bool"), {1}, QByteArray(1, first ? '\1' : '\0')}},
        {QStringLiteral("memory_tokens"), QStringLiteral("memory_pos_enc")});
    m_memories[m_at] = {r[0].data, r[1].data};
    m_pointers[m_at] = pointer;
    ++m_at;
    const auto forget = [this](auto &all, int last) {               // (the first one stays for good)
        for (auto i = all.begin(); i != all.end();) i = i->first > 0 && i->first < m_at - last ? all.erase(i) : std::next(i);
    };
    forget(m_memories, kMemories - 1);
    forget(m_pointers, kPointers - 1);
}
