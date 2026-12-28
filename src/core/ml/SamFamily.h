#pragma once
#include "AiWorkerHost.h"
#include <QStringList>

// What differs between the models of one kind that the Object Mask palette can use.
// A new one: a line in kFamilies and an entry in models.json.
namespace SamFamily {

struct Family { const char *id; int size, places; float mean[3], dev[3]; QStringList steps = {}; int heads = 0, parts = 0; };
inline const Family kFamilies[] = {
    {"sam21-", 1024, 64 * 64, {.485f, .456f, .406f}, {.229f, .224f, .225f}},
    // (the four layers that look at the whole picture at once)
    {"sam3", 1008, 72 * 72, {.5f, .5f, .5f}, {.5f, .5f, .5f},
     {QStringLiteral("/layers.7/attention/Softmax_output_0"), QStringLiteral("/layers.15/attention/Softmax_output_0"),
      QStringLiteral("/layers.23/attention/Softmax_output_0"), QStringLiteral("/layers.31/attention/Softmax_output_0")}, 16, 8},
};
inline const Family *of(const QString &model)
{
    for (const Family &f : kFamilies) if (model.startsWith(QLatin1String(f.id))) return &f;
    return nullptr;
}

// The network answers with one mask, the one it is most sure of: for one click mostly a
// part (the jacket). Inside it has three, from a part to the whole thing.
inline const QString kEncoder = QStringLiteral("vision_encoder.onnx");
inline const QString kThree = QStringLiteral("/Where_output_0");
inline AiNetwork encoder(const Family *f) { return {kEncoder, {}, f->steps, f->heads, f->parts}; }
inline AiNetwork decoder() { return {QStringLiteral("mask_decoder.onnx"), {kThree}}; }
// for following an object (SamMemory.h)
inline QList<AiNetwork> all(const Family *f)
{
    return {encoder(f), decoder(), {QStringLiteral("memory_encoder.onnx")},
            {QStringLiteral("memory_attention.onnx"), {}, {QStringLiteral("/self_attn/Softmax_output_0"), QStringLiteral("/cross_attn_image/Softmax_output_0")}, f->places, 8, true}};
}
constexpr int kTimeoutMs = 300000;                  // a big model on the processor, loading included

} // namespace SamFamily
