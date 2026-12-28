#include "HalfPrecision.h"

#include <QByteArray>
#include <QFile>
#include <QFloat16>
#include <QHash>
#include <QList>
#include <QSaveFile>
#include <QSet>
#include <cmath>
#include <cstring>
#include <vector>

namespace {

struct Problem { QString text; };

// ---- protobuf --------------------------------------------------------------

struct Bytes { const char *p = nullptr; qint64 n = 0; QByteArray str() const { return QByteArray(p, qsizetype(n)); } };

struct Field { int number = 0, wire = 0; quint64 value = 0; Bytes body, all; };     // all = with its tag

class Reader
{
public:
    explicit Reader(Bytes b) : m_p(b.p), m_end(b.p + b.n) {}
    bool next(Field *f)
    {
        if (m_p >= m_end) return false;
        const char *start = m_p;
        const quint64 tag = varint();
        *f = {int(tag >> 3), int(tag & 7), 0, {}, {}};
        switch (f->wire) {
        case 0: f->value = varint(); break;
        case 1: skip(8, f); break;
        case 2: skip(qint64(varint()), f); break;
        case 5: skip(4, f); break;
        default: throw Problem{QStringLiteral("this is not an ONNX file")};
        }
        f->all = {start, m_p - start};
        return true;
    }
private:
    quint64 varint()
    {
        quint64 v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (m_p >= m_end) break;
            const quint8 b = quint8(*m_p++);
            v |= quint64(b & 127) << shift;
            if (!(b & 128)) return v;
        }
        throw Problem{QStringLiteral("this is not an ONNX file")};
    }
    void skip(qint64 n, Field *f)
    {
        if (n < 0 || n > m_end - m_p) throw Problem{QStringLiteral("this is not an ONNX file")};
        f->body = {m_p, n};
        m_p += n;
    }
    const char *m_p, *m_end;
};

QByteArray varint(quint64 v)
{
    QByteArray o;
    do { const char low = char(v & 127); v >>= 7; o += v ? char(low | char(128)) : low; } while (v);
    return o;
}
QByteArray number(int field, quint64 v) { return varint(quint64(field) << 3) + varint(v); }
QByteArray head(int field, qint64 n) { return varint(quint64(field) << 3 | 2) + varint(quint64(n)); }
QByteArray text(int field, const QByteArray &s) { return head(field, s.size()) + s; }

// ---- the network -----------------------------------------------------------

enum Type { Float = 1, Int64 = 7, Bool = 9, Half = 10 };

struct Tensor { QByteArray name; int type = 0; QList<Bytes> dims; Bytes raw, all; bool other = false; };

Tensor tensor(Bytes b)
{
    Tensor t;
    t.all = b;
    Reader r(b);
    for (Field f; r.next(&f);) {
        if (f.number == 1) t.dims << f.all;
        else if (f.number == 2) t.type = int(f.value);
        else if (f.number == 8) t.name = f.body.str();
        else if (f.number == 9) t.raw = f.body;
        else if (f.number != 12) t.other = true;        // (12 = a comment) numbers kept in another way
    }
    return t;
}

struct Node {
    Bytes all;
    QList<QByteArray> in, out, inner;                   // inner: what the graphs inside it use from outside
    QByteArray op;
    int to = 0;                                         // Cast
    Bytes branch;                                       // If: the first of the two graphs inside
    Tensor value;                                       // Constant, ConstantOfShape
    bool live = false;                                  // depends on the network's input
};

void readGraphInside(Bytes b, QList<QByteArray> *uses);
Node node(Bytes b)
{
    Node n;
    n.all = b;
    Reader r(b);
    for (Field f; r.next(&f);) {
        if (f.number == 1) n.in << f.body.str();
        else if (f.number == 2) n.out << f.body.str();
        else if (f.number == 4) n.op = f.body.str();
        else if (f.number == 5) {
            QByteArray name;
            quint64 i = 0;
            Reader a(f.body);
            for (Field g; a.next(&g);) {
                if (g.number == 1) name = g.body.str();
                else if (g.number == 3) i = g.value;
                else if (g.number == 5) n.value = tensor(g.body);
                else if (g.number == 6) { readGraphInside(g.body, &n.inner); if (!n.branch.p) n.branch = g.body; }
            }
            if (name == "to") n.to = int(i);
        }
    }
    return n;
}
void readGraphInside(Bytes b, QList<QByteArray> *uses)
{
    QSet<QByteArray> made;
    Reader r(b);
    for (Field f; r.next(&f);) {
        if (f.number == 5) made << tensor(f.body).name;
        if (f.number == 12) { Reader o(f.body); for (Field g; o.next(&g);) if (g.number == 1 && !made.contains(g.body.str())) *uses << g.body.str(); }
        if (f.number != 1) continue;
        const Node n = node(f.body);
        for (const QByteArray &i : n.in + n.inner) if (!i.isEmpty() && !made.contains(i)) *uses << i;
        for (const QByteArray &o : n.out) made << o;
    }
}

int typeOfBranch(Bytes graph, QHash<QByteArray, int> types);

// The type of what a node gives, from that of what it gets.
int typeOf(const Node &n, const QHash<QByteArray, int> &types)
{
    static const QSet<QByteArray> whole{"Shape", "Size", "ArgMax", "ArgMin", "NonZero"},
        yesNo{"Equal", "Greater", "GreaterOrEqual", "Less", "LessOrEqual", "Not", "And", "Or", "Xor", "IsNaN", "IsInf"};
    if (n.op == "Cast") return n.to;
    if (n.op == "Constant" || n.op == "ConstantOfShape") return n.value.type ? n.value.type : n.op == "Constant" ? 0 : Float;
    if (whole.contains(n.op)) return Int64;
    if (yesNo.contains(n.op)) return Bool;
    if (n.op == "OneHot") return types.value(n.in.value(2));
    if (n.op == "If") return typeOfBranch(n.branch, types);
    return types.value(n.in.value(n.op == "Where" ? 1 : 0));
}

int typeOfBranch(Bytes graph, QHash<QByteArray, int> types)
{
    QList<Node> nodes;
    QByteArray result;
    Reader r(graph);
    for (Field f; r.next(&f);) {
        if (f.number == 1) nodes << node(f.body);
        else if (f.number == 5) { const Tensor t = tensor(f.body); types[t.name] = t.type; }
        else if (f.number == 12 && result.isEmpty()) { Reader o(f.body); for (Field g; o.next(&g);) if (g.number == 1) result = g.body.str(); }
    }
    for (const Node &n : std::as_const(nodes)) {
        const int type = typeOf(n, types);
        for (const QByteArray &o : n.out) types[o] = type;
    }
    return types.value(result);
}

constexpr qint64 kPiece = 1 << 20;

// The new file: pieces of the old one, new bytes, and numbers to be halved.
struct Piece { Bytes old; QByteArray fresh; bool halve = false; qint64 size() const { return fresh.isEmpty() ? (halve ? old.n / 2 : old.n) : fresh.size(); } };
class Out
{
public:
    void put(const QByteArray &b)
    {
        if (b.isEmpty()) return;
        if (!pieces.isEmpty() && !pieces.last().fresh.isEmpty()) pieces.last().fresh += b;
        else pieces << Piece{{}, b, false};
        size += b.size();
    }
    void put(Bytes b, bool halve = false) { if (b.n > 0) { pieces << Piece{b, {}, halve}; size += pieces.last().size(); } }
    void put(const Out &o) { for (const Piece &p : o.pieces) { if (p.fresh.isEmpty()) put(p.old, p.halve); else put(p.fresh); } }
    QList<Piece> pieces;
    qint64 size = 0;
};

Out halved(const Tensor &t, const QByteArray &name)
{
    if (t.other || t.raw.n % 4) throw Problem{QStringLiteral("the numbers of %1 are kept in a way that is not known").arg(QString::fromUtf8(t.name))};
    Out o;
    for (const Bytes &d : t.dims) o.put(d);
    o.put(number(2, Half) + (name.isEmpty() ? QByteArray() : text(8, name)) + head(9, t.raw.n / 2));
    o.put(t.raw, true);
    return o;
}

QByteArray cast(const QByteArray &from, const QByteArray &to, int type)
{
    const QByteArray attribute = text(1, "to") + number(3, quint64(type)) + number(20, 2);
    const QByteArray n = text(1, from) + text(2, to) + text(3, "half_" + to) + text(4, "Cast") + text(5, attribute);
    return text(1, n);
}

void write(const Out &o, QIODevice *to, const std::atomic_bool &cancel, const std::function<void(double)> &progress)
{
    std::vector<float> f;
    std::vector<qfloat16> h;
    qint64 done = 0;
    const auto put = [&](const char *p, qint64 n) {
        if (cancel) throw Problem{QStringLiteral("stopped")};
        if (to->write(p, n) != n) throw Problem{QStringLiteral("cannot write: ") + to->errorString()};
        done += n;
        if (progress) progress(double(done) / double(o.size));
    };
    for (const Piece &p : o.pieces) {
        if (!p.fresh.isEmpty()) { put(p.fresh.constData(), p.fresh.size()); continue; }
        if (!p.halve) { for (qint64 at = 0; at < p.old.n; at += kPiece) put(p.old.p + at, qMin(kPiece, p.old.n - at)); continue; }
        for (qint64 at = 0, all = p.old.n / 4; at < all; at += kPiece) {
            const qint64 n = qMin(kPiece, all - at);
            f.resize(size_t(n));
            h.resize(size_t(n));
            std::memcpy(f.data(), p.old.p + at * 4, size_t(n) * 4);
            for (float &x : f) {        // nothing becomes 0 or endless that was not
                const float a = std::abs(x);
                if (a > 0 && a < 1e-7f) x = std::copysign(1e-7f, x);
                else if (a > 65504 && std::isfinite(a)) x = std::copysign(65504.f, x);
            }
            qFloatToFloat16(h.data(), f.data(), n);
            put(reinterpret_cast<const char *>(h.data()), n * 2);
        }
    }
}

Out rewrite(Bytes file)
{
    QList<Bytes> modelRest;
    Bytes graph;
    Reader top(file);
    for (Field f; top.next(&f);) {
        if (f.number == 7) { if (graph.p) throw Problem{QStringLiteral("this ONNX file has two networks")}; graph = f.body; }
        else modelRest << f.all;
    }
    if (!graph.p) throw Problem{QStringLiteral("this is not an ONNX file")};

    QList<Node> nodes;
    QList<Tensor> numbers;
    QList<QByteArray> inputs, outputs;
    QList<Bytes> rest;
    Reader g(graph);
    for (Field f; g.next(&f);) {
        if (f.number == 1) nodes << node(f.body);
        else if (f.number == 5) numbers << tensor(f.body);
        else if (f.number == 13) continue;              // the types of the inner values: no longer true
        else {
            rest << f.all;
            if (f.number != 11 && f.number != 12) continue;
            Reader v(f.body);
            for (Field n; v.next(&n);) if (n.number == 1) (f.number == 11 ? inputs : outputs) << n.body.str();
        }
    }

    // what each value is, and whether it depends on the input
    QHash<QByteArray, int> types;
    QSet<QByteArray> live, table;
    for (const Tensor &t : std::as_const(numbers)) { types[t.name] = t.type; table << t.name; }
    for (const QByteArray &i : std::as_const(inputs)) if (!table.contains(i)) { live << i; types[i] = Float; }
    static const QSet<QByteArray> onlyShape{"Shape", "Size"};
    for (Node &n : nodes) {
        for (const QByteArray &i : n.in + n.inner) n.live = n.live || live.contains(i);
        n.live = n.live && !onlyShape.contains(n.op);
        if (n.live && !n.inner.isEmpty()) throw Problem{QStringLiteral("the network branches on its input")};
        const int type = typeOf(n, types);
        for (const QByteArray &o : n.out) { types[o] = type; if (n.live) live << o; }
    }

    // 32-bit values that stay so but are also wanted with 16 bits, and those that only change
    const auto wantsFull = [](const Node &n, int i) { return !n.live || (n.op == "Resize" && (i == 1 || i == 2)); };
    QSet<QByteArray> wanted16, wanted32;
    for (const Node &n : std::as_const(nodes)) {
        for (int i = 0; i < n.in.size(); ++i)
            if (types.value(n.in[i]) == Float && !live.contains(n.in[i])) (wantsFull(n, i) ? wanted32 : wanted16) << n.in[i];
        for (const QByteArray &i : n.inner) wanted32 << i;
    }
    for (const QByteArray &o : std::as_const(outputs)) if (!live.contains(o)) wanted32 << o;
    const auto turns = [&](const QByteArray &name) { return wanted16.contains(name) && !wanted32.contains(name); };

    Out out;
    QSet<QByteArray> there;                             // "<name>/16" made already
    const auto as16 = [&](const QByteArray &name) {
        if (turns(name) && (table.contains(name) || there.contains(name))) return name;
        const QByteArray n = name + "/16";
        if (!there.contains(n)) { out.put(cast(name, n, Half)); there << n; }
        return n;
    };
    for (const Node &n : std::as_const(nodes)) {
        const bool constant = n.op == "Constant" && n.value.type == Float && !n.value.other && turns(n.out.value(0));
        if (!n.live && !constant) { out.put(head(1, n.all.n)); out.put(n.all); continue; }
        if (constant) {
            Out t = halved(n.value, {}), a, all;
            a.put(text(1, "value") + number(20, 4) + head(5, t.size));
            a.put(t);
            all.put(text(2, n.out[0]) + text(4, n.op) + head(5, a.size));
            all.put(a);
            out.put(head(1, all.size));
            out.put(all);
            there << n.out[0];
            continue;
        }
        QByteArray b, after;
        int input = 0;
        Reader r(n.all);
        for (Field f; r.next(&f);) {
            if (f.number == 1) {
                const int i = input++;
                const QByteArray name = f.body.str();
                const bool full = types.value(name) != Float || wantsFull(n, i);
                if (full && types.value(name) == Float && live.contains(name)) throw Problem{QStringLiteral("a value the network works out is needed with 32 bits")};
                // the network's own input comes with 32 bits, every other live value has 16 already
                b += text(1, name.isEmpty() || full || (live.contains(name) && !inputs.contains(name)) ? name : as16(name));
            } else if (f.number == 2) {
                const QByteArray name = f.body.str();
                const bool final = outputs.contains(name) && types.value(name) == Float;
                b += text(2, final ? name + "/16" : name);
                if (final) after += cast(name + "/16", name, Float);
            } else if (f.number == 5 && n.op == "Cast" && n.to == Float) {
                b += text(5, text(1, "to") + number(3, Half) + number(20, 2));
            } else {
                b += f.all.str();
            }
        }
        for (const QByteArray &o : n.out)               // an output that the network itself goes on with
            if (outputs.contains(o) && types.value(o) == Float)
                for (const Node &m : std::as_const(nodes))
                    if (m.in.contains(o)) throw Problem{QStringLiteral("an output of the network is also used inside it")};
        out.put(text(1, b) + after);
    }
    for (const Tensor &t : std::as_const(numbers)) {
        if (t.type == Float && turns(t.name)) { const Out h = halved(t, t.name); out.put(head(5, h.size)); out.put(h); }
        else { out.put(head(5, t.all.n)); out.put(t.all); }
    }
    for (const Bytes &r : std::as_const(rest)) out.put(r);

    Out model;
    for (const Bytes &r : std::as_const(modelRest)) model.put(r);
    model.put(head(7, out.size));
    model.put(out);
    return model;
}

} // namespace

QString HalfPrecision::convert(const QString &from, const QString &to, const std::atomic_bool &cancel, const std::function<void(double)> &progress)
{
    QFile in(from);
    if (!in.open(QIODevice::ReadOnly)) return QStringLiteral("cannot read ") + from;
    const uchar *p = in.map(0, in.size());
    if (!p) return QStringLiteral("cannot read ") + from;
    QSaveFile out(to);
    if (!out.open(QIODevice::WriteOnly)) return QStringLiteral("cannot write ") + to;
    try {
        write(rewrite({reinterpret_cast<const char *>(p), in.size()}), &out, cancel, progress);
    } catch (const Problem &e) {
        out.cancelWriting();
        return e.text;
    }
    return out.commit() ? QString() : QStringLiteral("cannot write ") + to;
}
