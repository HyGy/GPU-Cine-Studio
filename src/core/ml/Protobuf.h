#pragma once
#include <QByteArray>
#include <QString>

// The little of the protobuf format that reading and writing ONNX files needs. A file that is
// not one: throws Protobuf::Problem.
namespace Protobuf {

struct Problem { QString text; };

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

inline QByteArray varint(quint64 v)
{
    QByteArray o;
    do { const char low = char(v & 127); v >>= 7; o += v ? char(low | char(128)) : low; } while (v);
    return o;
}
inline QByteArray number(int field, quint64 v) { return varint(quint64(field) << 3) + varint(v); }
inline QByteArray head(int field, qint64 n) { return varint(quint64(field) << 3 | 2) + varint(quint64(n)); }
inline QByteArray text(int field, const QByteArray &s) { return head(field, s.size()) + s; }

} // namespace Protobuf
