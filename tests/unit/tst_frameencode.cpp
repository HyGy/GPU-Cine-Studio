// FrameEncode (src/core/ai/FrameEncode.h): fit size, no upscale, png/jpeg.
#include <QtTest>

#include "core/ai/FrameEncode.h"

class TstFrameEncode : public QObject {
    Q_OBJECT
    static QImage sample(int w, int h)
    {
        QImage img(w, h, QImage::Format_RGBA8888);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                img.setPixelColor(x, y, QColor(x * 255 / std::max(1, w - 1), y * 255 / std::max(1, h - 1), 90, 255));
        return img;
    }
private slots:
    void fit_data()
    {
        QTest::addColumn<QSize>("src");
        QTest::addColumn<int>("maxDim");
        QTest::addColumn<QSize>("want");
        QTest::newRow("landscape") << QSize(1920, 1080) << 768 << QSize(768, 432);
        QTest::newRow("portrait") << QSize(1080, 1920) << 768 << QSize(432, 768);
        QTest::newRow("square") << QSize(1000, 1000) << 500 << QSize(500, 500);
        QTest::newRow("no upscale") << QSize(320, 180) << 768 << QSize(320, 180);
        QTest::newRow("exact") << QSize(768, 432) << 768 << QSize(768, 432);
        QTest::newRow("wide") << QSize(3840, 800) << 64 << QSize(64, 13);
        QTest::newRow("tiny side kept >= 1") << QSize(4000, 2) << 64 << QSize(64, 1);
    }
    void fit()
    {
        QFETCH(QSize, src);
        QFETCH(int, maxDim);
        QFETCH(QSize, want);
        QCOMPARE(FrameEncode::fitSize(src, maxDim), want);
    }
    void pngFullSizeIsLossless()
    {
        const QImage src = sample(64, 36);
        const FrameEncode::Result r = FrameEncode::encode(src, 3840, QStringLiteral("png"), 85);
        QVERIFY(r.ok);
        QCOMPARE(r.mimeType, QStringLiteral("image/png"));
        QCOMPARE(r.width, 64);
        QCOMPARE(r.height, 36);
        QVERIFY(r.bytes.startsWith("\x89PNG"));
        QImage back;
        QVERIFY(back.loadFromData(r.bytes, "PNG"));
        QCOMPARE(back.convertToFormat(QImage::Format_RGB888), src.convertToFormat(QImage::Format_RGB888));
    }
    void pngScaledKeepsAspect()
    {
        const FrameEncode::Result r = FrameEncode::encode(sample(640, 360), 160, QStringLiteral("png"), 85);
        QVERIFY(r.ok);
        QCOMPARE(r.width, 160);
        QCOMPARE(r.height, 90);
        QImage back;
        QVERIFY(back.loadFromData(r.bytes));
        QCOMPARE(back.size(), QSize(160, 90));
    }
    void jpegRoundTrip()
    {
        QImage flat(128, 72, QImage::Format_RGBA8888);
        flat.fill(QColor(200, 30, 30, 255));
        const FrameEncode::Result r = FrameEncode::encode(flat, 768, QStringLiteral("jpeg"), 85);
        if (!r.ok) QSKIP("no JPEG image plugin in this Qt installation");
        QCOMPARE(r.mimeType, QStringLiteral("image/jpeg"));
        QVERIFY(r.bytes.startsWith("\xff\xd8"));
        QImage back;
        QVERIFY(back.loadFromData(r.bytes, "JPEG"));
        const QColor c = back.pixelColor(64, 36);
        QVERIFY(std::abs(c.red() - 200) < 6 && c.green() < 40 && c.blue() < 40);
    }
    void jpegQualityChangesSize()
    {
        const QImage src = sample(256, 144);
        const auto lo = FrameEncode::encode(src, 768, QStringLiteral("jpeg"), 10);
        const auto hi = FrameEncode::encode(src, 768, QStringLiteral("jpeg"), 95);
        if (!lo.ok) QSKIP("no JPEG image plugin in this Qt installation");
        QVERIFY(lo.bytes.size() < hi.bytes.size());
    }
    void errors()
    {
        QCOMPARE(FrameEncode::encode(sample(8, 8), 64, QStringLiteral("gif"), 85).error, QStringLiteral("unsupported_format"));
        QCOMPARE(FrameEncode::encode(QImage(), 64, QStringLiteral("png"), 85).error, QStringLiteral("encode_failed"));
        QVERIFY(!FrameEncode::encode(QImage(), 64, QStringLiteral("jpeg"), 85).ok);
    }
};

QTEST_MAIN(TstFrameEncode)
#include "tst_frameencode.moc"
