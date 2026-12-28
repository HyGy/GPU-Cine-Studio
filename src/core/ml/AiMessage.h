#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>

// One input or output of a model. data: little endian, the last dimension
// runs fastest.
struct AiTensor {
    QString name;
    QString type;           // "f32" | "f16" | "i64" | "i32" | "bool" | "u8" (pictures; no input of a model)
    QList<qint64> shape;
    QByteArray data;
};

// The messages between the editor and its AI worker process
// (`gpu-cine-studio --ai-worker`), both ways over a pipe, little endian:
//   u32 length of the header | header (JSON) | payload
// Header: the message's own fields + "payload" (bytes that follow) +
// "tensors" [{name, type, shape, bytes}] in payload order.
struct AiMessage {
    QJsonObject header;
    QList<AiTensor> tensors;

    static constexpr quint32 kMaxHeader = 1024 * 1024;
    static constexpr qint64 kMaxPayload = 512LL * 1024 * 1024;
    static constexpr int kMaxTensors = 64, kMaxRank = 8;

    // Bytes a tensor of this type and shape has; -1 = unknown type, a negative
    // size or more than kMaxPayload.
    static qint64 bytesOf(const QString &type, const QList<qint64> &shape);
    // "" = fine, else what is wrong with it.
    static QString problem(const AiTensor &t);

    // Empty + *error when a tensor or a limit is broken.
    QByteArray encode(QString *error = nullptr) const;
};

// Puts the messages together from the pieces that arrive. After an error the
// stream cannot be read any further.
class AiMessageReader {
public:
    void feed(const QByteArray &bytes) { if (m_error.isEmpty()) m_buf += bytes; }
    bool next(AiMessage *out);      // false: not complete yet, or error()
    QString error() const { return m_error; }

private:
    bool fail(const QString &why) { m_error = why; m_buf.clear(); return false; }
    QByteArray m_buf;
    QJsonObject m_header;
    qint64 m_payload = -1;          // -1 = the header is not read yet
    QString m_error;
};
