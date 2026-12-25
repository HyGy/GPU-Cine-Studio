#include <QtTest>
#include <cmath>
#include <functional>

#include "core/ml/AutoLutMath.h"

using namespace AutoLutMath;

namespace {
QImage made(int w, int h)
{
    QImage img(w, h, QImage::Format_RGBA8888);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) img.setPixel(x, y, qRgb((x * 3 + y) % 256, (x + y * 2) % 200, (x * y / 97) % 256));
    return img;
}
float at(const AiTensor &t, qsizetype i) { return reinterpret_cast<const float *>(t.data.constData())[i]; }
AiTensor f32(const QString &name, const QList<qint64> &shape, const std::function<float(qsizetype)> &value)
{
    qsizetype n = 1;
    for (const qint64 d : shape) n *= d;
    QByteArray b(n * 4, '\0');
    for (qsizetype i = 0; i < n; ++i) reinterpret_cast<float *>(b.data())[i] = value(i);
    return {name, QStringLiteral("f32"), shape, b};
}
float value(const Lut3 &l, int r, int g, int b, int c) { return l.v[size_t(((b * l.n + g) * l.n + r) * 3 + c)]; }
}

class TestAutoLutMath : public QObject {
    Q_OBJECT
private slots:
    // Numbers of the model's own prepare_model_inputs() (NumPy, OpenCV) for this picture.
    void inputs()
    {
        const QList<AiTensor> t = autoLutInputs(made(640, 360));
        QCOMPARE(t.size(), 2);
        const AiTensor &rgba = t[0], &stats = t[1];
        QCOMPARE(rgba.shape, (QList<qint64>{1, 4, 224, 224}));
        QCOMPARE(stats.shape, (QList<qint64>{1, 762}));
        const QList<std::pair<int, float>> want{{0, .030712f}, {40, .040278f}, {100, .029449f}, {128, .008232f}, {140, .037416f},
            {190, .364423f}, {200, .083503f}, {215, .524074f}, {230, .516908f}, {245, .162811f}, {300, .025259f}, {500, 0.f}, {761, 0.f}};
        for (const auto &[i, v] : want) QVERIFY2(std::abs(at(stats, i) - v) < 2e-5f, qPrintable(QStringLiteral("%1: %2, not %3").arg(i).arg(at(stats, i)).arg(v)));
        double sum = 0;
        for (int i = 0; i < 762; ++i) sum += at(stats, i);
        QVERIFY2(std::abs(sum - 70.63577) < 1e-3, qPrintable(QString::number(sum)));
        const auto px = [&](int c, int y, int x) { return at(rgba, (c * 224 + y) * 224 + x); };
        const QList<std::pair<float, float>> pixels{{px(0, 0, 0), .012658f}, {px(1, 100, 57), .336645f}, {px(2, 223, 223), .213089f},
                                                    {px(0, 111, 200), .406558f}, {px(3, 5, 5), 1.f}};
        for (const auto &[is, v] : pixels) QVERIFY2(std::abs(is - v) < 2e-5f, qPrintable(QStringLiteral("%1, not %2").arg(is).arg(v)));
    }
    void smallAndHugePictures()
    {
        for (const QSize s : {QSize(1, 1), QSize(8, 5), QSize(2000, 30), QSize(1080, 1920)})
            for (const AiTensor &t : autoLutInputs(made(s.width(), s.height())) + deepLpfInputs(made(s.width(), s.height())))
                for (qsizetype i = 0; i < t.data.size() / 4; ++i) QVERIFY(std::isfinite(at(t, i)));
        QVERIFY(autoLutInputs(QImage()).isEmpty());
        QVERIFY(deepLpfInputs(QImage()).isEmpty());
    }
    void answerOfAutoLut()
    {
        // the curves square, the cube swaps red and blue
        const AiTensor one = f32("lut_1d", {1, 3, 256}, [](qsizetype i) { const float x = float(i % 256) / 255; return x * x; });
        const AiTensor three = f32("lut_3d", {1, 3, 33, 33, 33}, [](qsizetype i) {
            const qsizetype c = i / 35937, r = i % 33, g = i / 33 % 33, b = i / 1089 % 33;
            return float(c == 0 ? b : c == 1 ? g : r) / 32; });
        const Lut3 l = autoLutResult({three, one});
        QVERIFY(!l.isNull());
        QVERIFY(std::abs(value(l, 32, 0, 0, 0)) < 1e-4 && std::abs(value(l, 32, 0, 0, 2) - 1) < 1e-4);
        QVERIFY(std::abs(value(l, 16, 8, 4, 2) - 0.25f) < 1e-3 && std::abs(value(l, 16, 8, 4, 1) - 0.0625f) < 1e-3);
        QVERIFY(autoLutResult({one}).isNull());
        QVERIFY(autoLutResult({one, f32("lut_3d", {1, 3, 17, 17, 17}, [](qsizetype) { return 0.f; })}).isNull());
        QVERIFY(autoLutResult({one, f32("lut_3d", {1, 3, 33, 33, 33}, [](qsizetype) { return NAN; })}).isNull());
    }
    void fitted()
    {
        const AiTensor in = deepLpfInputs(made(960, 512)).first();
        const auto change = [](float v) { return 0.1f + 0.7f * v; };
        AiTensor out = in;
        for (qsizetype i = 0; i < out.data.size() / 4; ++i) reinterpret_cast<float *>(out.data.data())[i] = change(at(in, i));
        const Lut3 l = fit(in, out);
        QVERIFY(!l.isNull());
        double worst = 0;
        for (const int c : {4, 12, 20}) for (int k = 0; k < 3; ++k) worst = std::max<double>(worst, std::abs(value(l, c, c, c, k) - change(float(c) / 32)));
        QVERIFY2(worst < 0.02, qPrintable(QString::number(worst)));
        // a colour that is not in the picture (green stays below 200) still gets something near
        QVERIFY(std::abs(value(l, 0, 32, 0, 1) - change(1)) < 0.12);
        out.shape = {1, 3, 960, 512};
        QVERIFY(fit(in, out).isNull());
    }
    void cube()
    {
        Lut3 l = Lut3::identity(5);
        l.v[3] = 0.123456f;
        QString why;
        const Lut3 back = fromCube(toCube(l, "a \"b\"\nc"), &why);
        QVERIFY2(!back.isNull(), qPrintable(why));
        for (size_t i = 0; i < l.v.size(); ++i) QVERIFY(std::abs(l.v[i] - back.v[i]) < 1e-6);
        QVERIFY(!fromCube("# x\r\nLUT_3D_SIZE 2\r\n" + QByteArray("0 0 0\r\n").repeated(8), &why).isNull());
        for (const QByteArray &bad : {QByteArray(), QByteArray("hello"), QByteArray("LUT_1D_SIZE 2\n0 0 0\n1 1 1\n"), QByteArray("LUT_3D_SIZE 2\n0 0 0\n"),
                                      QByteArray("LUT_3D_SIZE 1\n0 0 0\n"), QByteArray("LUT_3D_SIZE 2\n") + QByteArray("0 0 0\n").repeated(9),
                                      QByteArray("LUT_3D_SIZE 2\n") + QByteArray("0 x 0\n").repeated(8), QByteArray("LUT_3D_SIZE 2\n") + QByteArray("nan 0 0\n").repeated(8),
                                      QByteArray("0 0 0\n")}) {
            why.clear();
            QVERIFY(fromCube(bad, &why).isNull());
            QVERIFY(!why.isEmpty());
        }
    }
    void applied()
    {
        const QImage p = made(64, 36);
        const QImage same = apply(Lut3::identity(kSize), p);
        for (int y = 0; y < 36; ++y) for (int x = 0; x < 64; ++x)
            QVERIFY(std::abs(qRed(p.pixel(x, y)) - qRed(same.pixel(x, y))) <= 1 && std::abs(qBlue(p.pixel(x, y)) - qBlue(same.pixel(x, y))) <= 1);
    }
};
QTEST_GUILESS_MAIN(TestAutoLutMath)
#include "tst_autolutmath.moc"
