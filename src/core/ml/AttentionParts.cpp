#include "AttentionParts.h"
#include "Protobuf.h"

#include <QHash>
#include <QList>
#include <algorithm>

using namespace Protobuf;

namespace {

struct Node { Bytes all; QList<QByteArray> in, out; QByteArray op; };

Node read(const Field &f)
{
    Node n;
    n.all = f.all;
    Reader r(f.body);
    for (Field g; r.next(&g);) {
        if (g.number == 1) n.in << g.body.str();
        else if (g.number == 2) n.out << g.body.str();
        else if (g.number == 4) n.op = g.body.str();
    }
    return n;
}

QByteArray write(const char *op, const QList<QByteArray> &in, const QList<QByteArray> &out, int axis = 100)
{
    QByteArray n;
    for (const QByteArray &i : in) n += text(1, i);
    for (const QByteArray &o : out) n += text(2, o);
    n += text(4, op);
    if (axis != 100) n += text(5, text(1, "axis") + number(3, quint64(qint64(axis))) + number(20, 2));     // an int
    return text(1, n);
}

} // namespace

QByteArray AttentionParts::split(char *file, qint64 size, const QStringList &steps, int heads, int parts, bool rows)
{
    if (steps.isEmpty() || parts < 2 || heads % parts) return {};
    try {
        QList<Node> nodes;
        Reader model({file, size});
        for (Field f; model.next(&f);) {
            if (f.number != 7) continue;
            Reader graph(f.body);
            for (Field g; graph.next(&g);) if (g.number == 1) nodes << read(g);
        }
        QHash<QByteArray, int> from, users, user;           // which node makes a value; how many use it, and the last of them
        for (int i = 0; i < nodes.size(); ++i) {
            for (const QByteArray &o : std::as_const(nodes[i].out)) from.insert(o, i);
            for (const QByteArray &n : std::as_const(nodes[i].in)) { ++users[n]; user[n] = i; }
        }
        QByteArray more;
        const QByteArray sizes = "gcs_heads";
        int found = 0;
        for (int i = 0; i < nodes.size(); ++i) {
            const Node &soft = nodes[i];
            if (soft.op != "Softmax" || soft.in.size() != 1 || soft.out.size() != 1) continue;
            const QString name = QString::fromUtf8(soft.out[0]);
            if (std::none_of(steps.begin(), steps.end(), [&name](const QString &s) { return name.endsWith(s); })) continue;
            // MatMul(q, k) -> Softmax -> MatMul(that, v), and nobody else looks at what is between
            const int a = from.value(soft.in[0], -1), b = users.value(soft.out[0]) == 1 ? user.value(soft.out[0]) : -1;
            if (a < 0 || b < 0 || nodes[a].op != "MatMul" || nodes[b].op != "MatMul" || users.value(soft.in[0]) != 1
                || nodes[a].in.size() != 2 || nodes[b].in.size() != 2 || nodes[b].in[0] != soft.out[0]) continue;
            const auto called = [found](char what, int k) { return "gcs_" + QByteArray::number(found) + what + QByteArray::number(k); };
            const auto apart = [&](const QByteArray &value, char what) {
                QList<QByteArray> out;
                for (int k = 0; k < parts; ++k) out << called(what, k);
                more += write("Split", {value, sizes}, out, rows ? -2 : 1);
            };
            apart(nodes[a].in[0], 'q');
            if (!rows) { apart(nodes[a].in[1], 'k'); apart(nodes[b].in[1], 'v'); }
            QList<QByteArray> done;
            for (int k = 0; k < parts; ++k) {
                more += write("MatMul", {called('q', k), rows ? nodes[a].in[1] : called('k', k)}, {called('a', k)});
                more += write("Softmax", {called('a', k)}, {called('s', k)}, -1);
                more += write("MatMul", {called('s', k), rows ? nodes[b].in[1] : called('v', k)}, {called('o', k)});
                done << called('o', k);
            }
            more += write("Concat", done, nodes[b].out, rows ? -2 : 1);
            // GraphProto has no field 3: whoever reads the file passes over it
            for (const int old : {a, i, b}) file[nodes[old].all.p - file] = char(3 << 3 | 2);
            ++found;
        }
        if (!found) return {};
        QByteArray each;
        for (int k = 0; k < parts; ++k) each += varint(quint64(heads / parts));
        more += text(5, number(1, quint64(parts)) + number(2, 7) + text(7, each) + text(8, sizes));      // int64 values
        return text(7, more);
    } catch (const Problem &) {
        return {};
    }
}
