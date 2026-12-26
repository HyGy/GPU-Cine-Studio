#pragma once
#include <QByteArray>
#include <QFile>
#include <QString>
#include <functional>
#include <vector>

// A Whisper model as its author published it (Hugging Face: model.safetensors
// and vocab.json), read by whisper.cpp as if it were its own ggml file: nothing
// is converted on the disk. The numbers are handed over as they are; only what
// whisper.cpp wants as 32-bit is widened.
//
// `narrow` makes the big tables smaller while loading (8-bit, for a GPU without
// room for the whole). The model needs `mel128.bin`, Whisper's own sound filters.
class SafetensorsModel {
public:
    // (type, 32-bit numbers, out, rows, numbers in a row) -> bytes written
    using Narrow = std::function<size_t(const float *, void *, qint64, qint64)>;
    struct Narrowing { int ftype = 0, type = 0; double bytesPerNumber = 0; Narrow run; };

    bool open(const QString &model, const QString &vocabulary, const Narrowing &narrow, QString *error);
    qint64 numberBytes() const { return m_numberBytes; }       // of the tables, as published

    size_t read(void *out, size_t n);           // whisper_model_loader
    bool atEnd() const { return m_chunk >= m_chunks.size(); }

private:
    enum Kind { Bytes, Mapped, Wide, Narrowed };
    struct Chunk { Kind kind; QByteArray bytes; const uchar *data = nullptr; qint64 numbers = 0, rowNumbers = 0; bool half = true; };
    QByteArray make(const Chunk &c) const;

    QFile m_file;
    std::vector<Chunk> m_chunks;
    size_t m_chunk = 0;
    qint64 m_at = 0, m_numberBytes = 0;
    QByteArray m_now;
    bool m_made = false;
    Narrowing m_narrow;
};
