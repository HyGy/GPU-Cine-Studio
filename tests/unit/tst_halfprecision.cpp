#include "core/ml/AttentionParts.h"
#include "core/ml/HalfPrecision.h"

#include <QFloat16>
#include <QTemporaryDir>
#include <QtTest>

namespace {
QByteArray varint(quint64 v) { QByteArray o; do { char c = char(v & 127); v >>= 7; o += v ? char(c | 128) : c; } while (v); return o; }
QByteArray f(int n, quint64 v) { return varint(quint64(n) << 3) + varint(v); }
QByteArray f(int n, const QByteArray &b) { return varint(quint64(n) << 3 | 2) + varint(quint64(b.size())) + b; }
QByteArray floats(std::initializer_list<float> l) { QByteArray b; for (float x : l) b.append(reinterpret_cast<const char *>(&x), 4); return b; }
QByteArray tensor(const QByteArray &name, const QByteArray &raw, int type = 1) { return f(1, quint64(raw.size() / 4)) + f(2, quint64(type)) + (name.isEmpty() ? QByteArray() : f(8, name)) + f(9, raw); }
QByteArray node(const QByteArray &op, const QList<QByteArray> &in, const QByteArray &out, const QByteArray &attribute = {})
{
    QByteArray b;
    for (const QByteArray &i : in) b += f(1, i);
    b += f(2, out) + f(3, "n_" + out) + f(4, op);
    return f(1, attribute.isEmpty() ? b : b + f(5, attribute));
}
QByteArray port(const QByteArray &name) { return f(1, name) + f(2, f(1, f(1, 1) + f(2, f(1, f(1, 3))))); }
QByteArray model(const QByteArray &nodes, const QByteArray &numbers, const QByteArray &output = "y")
{
    return f(1, 8) + f(7, nodes + f(2, "made") + numbers + f(11, port("x")) + f(12, port(output))) + f(8, f(1, "") + f(2, 17));
}
QByteArray read(const QString &p) { QFile file(p); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray(); }
QByteArray halves(std::initializer_list<float> l) { QByteArray b; for (float x : l) { const qfloat16 h(x); b.append(reinterpret_cast<const char *>(&h), 2); } return b; }
}

class TestHalfPrecision : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_error;
    QByteArray run(const QByteArray &from)
    {
        const QString a = m_dir.filePath("a.onnx"), b = m_dir.filePath("b.onnx");
        QFile::remove(b);
        QFile file(a);
        if (!file.open(QIODevice::WriteOnly)) return {};
        file.write(from);
        file.close();
        m_error = HalfPrecision::convert(a, b, std::atomic_bool(false));
        return read(b);
    }
private slots:
    void largeStepsInParts()
    {
        const QByteArray before = node("MatMul", {"q", "k"}, "m"), soft = node("Softmax", {"m"}, "l7/Softmax_out"), after = node("MatMul", {"l7/Softmax_out", "v"}, "y");
        const QByteArray whole = model(node("Relu", {"x"}, "q") + before + soft + after, {});
        QByteArray file = whole;
        const QByteArray more = AttentionParts::split(file.data(), file.size(), {"7/Softmax_out"}, 16, 4);
        // the three are passed over from now on (field 3), nothing else changed
        QCOMPARE(file.size(), whole.size());
        QVERIFY(!file.contains(before) && !file.contains(soft) && !file.contains(after) && file.contains(node("Relu", {"x"}, "q")));
        int other = 0;
        for (int i = 0; i < whole.size(); ++i) other += whole[i] != file[i];
        QCOMPARE(other, 3);
        QCOMPARE(more.count("MatMul"), 8);
        QCOMPARE(more.count("Softmax"), 4);
        QCOMPARE(more.count("Split"), 3);
        QVERIFY(more.contains(f(1, "gcs_0o3") + f(2, "y") + f(4, "Concat")));
        QVERIFY(more.contains(f(7, QByteArray(4, 4)) + f(8, "gcs_heads")));
        // one head: only the first input goes in parts, along the places
        QByteArray again = whole;
        const QByteArray rows = AttentionParts::split(again.data(), again.size(), {"7/Softmax_out"}, 16, 4, true);
        QCOMPARE(rows.count("Split"), 1);
        QVERIFY(rows.contains(f(1, "gcs_0q1") + f(1, "k") + f(2, "gcs_0a1")) && rows.contains(f(1, "gcs_0s1") + f(1, "v")));
        // not there, looked at by somebody else, cannot be divided, no such file: nothing happens
        for (const auto &[text, step, parts] : std::initializer_list<std::tuple<QByteArray, QString, int>>{
                 {whole, "8/Softmax_out", 4}, {model(before + soft + after + node("Relu", {"m"}, "z"), {}), "7/Softmax_out", 4}, {whole, "7/Softmax_out", 5}, {QByteArray("no network"), "7/Softmax_out", 4}}) {
            QByteArray same = text;
            QVERIFY(AttentionParts::split(same.data(), same.size(), {step}, 16, parts).isEmpty());
            QCOMPARE(same, text);
        }
    }
    void numbers()
    {
        const QByteArray r = run(model(node("Mul", {"x", "w"}, "y"), f(5, tensor("w", floats({1.5f, 1e-12f, -1e9f})))));
        QCOMPARE(m_error, QString());
        // tiny ones do not become 0, big ones do not become endless
        QVERIFY(r.contains(f(2, 10) + f(8, "w") + f(9, halves({1.5f, 1e-7f, -65504.f}))));
        QVERIFY(!r.contains(floats({1.5f})));
        // the ports stay: a change of type behind the input and before the output
        QVERIFY(r.contains(f(11, port("x"))) && r.contains(f(12, port("y"))));
        QVERIFY(r.contains(f(1, "x") + f(2, "x/16")) && r.contains(f(1, "y/16") + f(2, "y")));
        QVERIFY(r.contains(f(1, "x/16") + f(1, "w") + f(2, "y/16")));
    }
    void whatDoesNotDependOnTheInputStays()
    {
        // w -> Sin -> s, used with the input: the table is worked out with 32 bits
        const QByteArray sin = node("Sin", {"w"}, "s");
        const QByteArray r = run(model(sin + node("Mul", {"x", "s"}, "y"), f(5, tensor("w", floats({1, 2, 3})))));
        QCOMPARE(m_error, QString());
        QVERIFY(r.contains(sin) && r.contains(floats({1, 2, 3})) && r.contains(f(1, "s") + f(2, "s/16")));
    }
    void scalesOfResizeStay()
    {
        const QByteArray r = run(model(node("Resize", {"x", "", "scales"}, "y"), f(5, tensor("scales", floats({1, 1, 2})))));
        QCOMPARE(m_error, QString());
        QVERIFY(r.contains(floats({1, 1, 2})) && r.contains(f(1, "x/16") + f(1, "") + f(1, "scales")));
    }
    void castsTurn()
    {
        const auto to = [](int type) { return f(1, "to") + f(3, quint64(type)) + f(20, 2); };
        const QByteArray r = run(model(node("Cast", {"x"}, "a", to(7)) + node("Cast", {"a"}, "b", to(1)) + node("Relu", {"b"}, "y"), {}));
        QCOMPARE(m_error, QString());
        QVERIFY(r.contains(f(1, "a") + f(2, "b") + f(3, "n_b") + f(4, "Cast") + f(5, to(10))));
        QVERIFY(r.contains(f(4, "Cast") + f(5, to(7))));
    }
    void constants()
    {
        const QByteArray r = run(model(node("Constant", {}, "c", f(1, "value") + f(20, 4) + f(5, tensor({}, floats({0.5f, 2, 4})))) + node("Add", {"x", "c"}, "y"), {}));
        QCOMPARE(m_error, QString());
        QVERIFY(r.contains(halves({0.5f, 2, 4})) && !r.contains(floats({0.5f, 2, 4})));
    }
    void refused_data()
    {
        QTest::addColumn<QByteArray>("file");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("text") << QByteArray("this is not a network at all");
        const QByteArray whole = model(node("Mul", {"x", "w"}, "y"), f(5, tensor("w", floats({1, 2, 3}))));
        QTest::newRow("cut") << whole.left(whole.size() / 2);
        QTest::newRow("output used inside") << model(node("Relu", {"x"}, "y") + node("Relu", {"y"}, "z"), {});
        QTest::newRow("numbers kept in another way") << model(node("Mul", {"x", "w"}, "y"), f(5, f(1, 1) + f(2, 1) + f(4, floats({1})) + f(8, "w")));
    }
    void refused()
    {
        QFETCH(QByteArray, file);
        QVERIFY(run(file).isEmpty());
        QVERIFY(!m_error.isEmpty() && !QFile::exists(m_dir.filePath("b.onnx")));
    }
    void stopped()
    {
        run(model(node("Relu", {"x"}, "y"), {}));
        QFile::remove(m_dir.filePath("b.onnx"));
        QVERIFY(!HalfPrecision::convert(m_dir.filePath("a.onnx"), m_dir.filePath("b.onnx"), std::atomic_bool(true)).isEmpty());
        QVERIFY(!QFile::exists(m_dir.filePath("b.onnx")));
    }
};

QTEST_GUILESS_MAIN(TestHalfPrecision)
#include "tst_halfprecision.moc"
