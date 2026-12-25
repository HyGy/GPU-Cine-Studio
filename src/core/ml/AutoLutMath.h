#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>
#include <vector>

#include "AiMessage.h"

// Picture and LUT arithmetic of the automatic colour models (AutoColour.h):
// what goes into a model, and how its answer becomes one 3D LUT. No state,
// callable on any thread.
namespace AutoLutMath {

// A 3D LUT for values 0..1: n*n*n times r, g, b; red changes fastest (the
// order of a .cube file).
struct Lut3 {
    int n = 0;
    std::vector<float> v;
    bool isNull() const { return n < 2 || v.size() != size_t(n) * n * n * 3; }
    static Lut3 identity(int n);
};

constexpr int kSize = 33;

QImage apply(const Lut3 &lut, const QImage &picture);           // -> RGBA8888
QByteArray toCube(const Lut3 &lut, const QString &title);
// A null LUT and *error when the text is no 3D LUT.
Lut3 fromCube(const QByteArray &text, QString *error);

// AutoLUT (Mario Bock): "rgba_224" and "stats_762", as the model's own
// prepare_model_inputs() makes them.
QList<AiTensor> autoLutInputs(const QImage &picture);
// Its answers, a curve per channel and then a 3D LUT, put into one LUT.
// Null when the tensors do not have the expected shape.
Lut3 autoLutResult(const QList<AiTensor> &outputs);
Lut3 mean(const Lut3 &a, const Lut3 &b);

// DeepLPF (Moran et al.): "image" 960x512 -> a corrected picture. A picture
// that stands upright is laid on its side: no place matters for the LUT.
QList<AiTensor> deepLpfInputs(const QImage &picture);
// The LUT that turns `in` into `out` as well as one LUT can; colours that are
// not in the picture follow their neighbours. Both f32 [1, 3, h, w].
Lut3 fit(const AiTensor &in, const AiTensor &out);

} // namespace AutoLutMath
