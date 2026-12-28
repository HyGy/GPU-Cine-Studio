#include "AiMessage.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QtEndian>

qint64 AiMessage::bytesOf(const QString &type, const QList<qint64> &shape)
{
    qint64 n = type == QLatin1String("f32") ? 4 : type == QLatin1String("f16") ? 2 : type == QLatin1String("i64") ? 8
             : type == QLatin1String("i32") ? 4 : type == QLatin1String("bool") || type == QLatin1String("u8") ? 1 : -1;
    if (n < 0 || shape.size() > kMaxRank) return -1;
    for (const qint64 d : shape) {
        if (d < 0 || (d > 0 && n > kMaxPayload / d)) return -1;
        n *= d;
    }
    return n;
}

QString AiMessage::problem(const AiTensor &t)
{
    const qint64 want = bytesOf(t.type, t.shape);
    if (want < 0) return QStringLiteral("tensor \"%1\": unknown type or impossible shape").arg(t.name);
    if (want != t.data.size())
        return QStringLiteral("tensor \"%1\": its shape needs %2 bytes, it has %3").arg(t.name).arg(want).arg(t.data.size());
    return {};
}

QByteArray AiMessage::encode(QString *error) const
{
    const auto fail = [error](const QString &why) { if (error) *error = why; return QByteArray(); };
    if (tensors.size() > kMaxTensors) return fail(QStringLiteral("too many tensors"));
    QJsonArray list;
    qint64 payload = 0;
    for (const AiTensor &t : tensors) {
        const QString why = problem(t);
        if (!why.isEmpty()) return fail(why);
        QJsonArray shape;
        for (const qint64 d : t.shape) shape.append(d);
        list.append(QJsonObject{{QStringLiteral("name"), t.name}, {QStringLiteral("type"), t.type},
                                {QStringLiteral("shape"), shape}, {QStringLiteral("bytes"), qint64(t.data.size())}});
        payload += t.data.size();
    }
    if (payload > kMaxPayload) return fail(QStringLiteral("the data is too big"));
    QJsonObject h = header;
    h[QStringLiteral("tensors")] = list;
    h[QStringLiteral("payload")] = payload;
    const QByteArray json = QJsonDocument(h).toJson(QJsonDocument::Compact);
    if (json.size() > qsizetype(kMaxHeader)) return fail(QStringLiteral("the header is too big"));
    QByteArray out;
    out.reserve(4 + json.size() + payload);
    const quint32 n = qToLittleEndian(quint32(json.size()));
    out.append(reinterpret_cast<const char *>(&n), 4);
    out.append(json);
    for (const AiTensor &t : tensors) out.append(t.data);
    return out;
}

bool AiMessageReader::next(AiMessage *out)
{
    if (!m_error.isEmpty()) return false;
    if (m_payload < 0) {
        if (m_buf.size() < 4) return false;
        const quint32 n = qFromLittleEndian<quint32>(m_buf.constData());
        if (n == 0 || n > AiMessage::kMaxHeader) return fail(QStringLiteral("bad header length"));
        if (m_buf.size() < 4 + qsizetype(n)) return false;
        const QJsonDocument doc = QJsonDocument::fromJson(m_buf.mid(4, n));
        if (!doc.isObject()) return fail(QStringLiteral("the header is not JSON"));
        m_header = doc.object();
        const QJsonValue p = m_header.value(QLatin1String("payload"));
        const qint64 payload = p.isUndefined() ? 0 : p.toInteger(-1);
        if (payload < 0 || payload > AiMessage::kMaxPayload) return fail(QStringLiteral("bad payload size"));
        m_payload = payload;
        m_buf.remove(0, 4 + qsizetype(n));
    }
    if (m_buf.size() < m_payload) return false;

    out->tensors.clear();
    const QJsonArray list = m_header.value(QLatin1String("tensors")).toArray();
    if (list.size() > AiMessage::kMaxTensors) return fail(QStringLiteral("too many tensors"));
    qint64 at = 0;
    for (const QJsonValue &v : list) {
        const QJsonObject o = v.toObject();
        AiTensor t;
        t.name = o.value(QLatin1String("name")).toString();
        t.type = o.value(QLatin1String("type")).toString();
        for (const QJsonValue &d : o.value(QLatin1String("shape")).toArray()) t.shape << d.toInteger(-1);
        const qint64 bytes = o.value(QLatin1String("bytes")).toInteger(-1);
        if (bytes < 0 || bytes > m_payload - at) return fail(QStringLiteral("a tensor is longer than the payload"));
        t.data = m_buf.mid(at, bytes);
        at += bytes;
        const QString why = AiMessage::problem(t);
        if (!why.isEmpty()) return fail(why);
        out->tensors << t;
    }
    if (at != m_payload) return fail(QStringLiteral("the payload is longer than its tensors"));
    out->header = m_header;
    m_buf.remove(0, m_payload);
    m_payload = -1;
    return true;
}
