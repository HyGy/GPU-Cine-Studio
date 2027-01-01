#pragma once
#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

// The built-in list of AI models and of the runtimes that run them
// (src/core/ml/models.json). Files are downloaded only from the addresses in
// it, and only accepted with the size and SHA-256 written there.
struct AiFile {
    QString name, url, sha256;
    qint64 size = 0;
    qint64 offset = -1;         // >= 0: only this part of the file at `url` (size and SHA-256 are the part's)
};

struct AiEntry {
    QString id, name, version, author, homepage, licenceName, licenceUrl;
    QStringList devices;        // what it can run on: "cpu", "gpu"
    QList<AiFile> files;
    // models
    QString task, summary, attribution, trainingData;
    QStringList runtimes;       // everything that must be there to run it
    // The network itself when the author's file only has its numbers: a file of
    // the program (:/ml/<graph>) that is put beside it and refers to it.
    QString graph;
    // Networks (names of `files`) that the program can rewrite with 16-bit numbers
    // (HalfPrecision.h), and what the model as it is takes of a GPU's memory, in MB.
    QStringList halves;
    int videoMemory = 0;
    // Sizes its author left open, by name: they are set when it is loaded. (With open ones the GPU
    // plugin gives wrong numbers on Intel for ViTMatte, 2026-12-29.)
    QMap<QString, int> fixed;
    // "" = ONNX Runtime (AiWorkerHost); "whisper" = whisper.cpp, which comes with
    // the program (core/speech/Speech.h) and needs no runtime; "tinyasr" = TinyASR,
    // the same way, on the processor only; "voice" = the file is
    // itself the program that is run (core/voice/CleanVoice.h). wordTimes: the
    // model's kind, for the times of the words.
    QString engine, wordTimes;
    // One model of a family with one for each language (buzzasr.json): `language`
    // as Whisper names it, `prompt` = the language it is told, the makers' own
    // measurement of wrong letters (percent) and that of plain Whisper.
    // A language pack of TinyASR (tinyasr.json) has several: both lists with commas.
    QString family, language, languageName, prompt;
    double errors = 0, errorsPlain = 0;
    // runtimes: each file is an archive; `take` = what is unpacked from it
    QStringList take;
    QString library;
    qint64 unpackedSize = 0;

    qint64 downloadSize() const { qint64 n = 0; for (const AiFile &f : files) n += f.size; return n; }
};

struct AiCatalogue {
    QList<AiEntry> models, runtimes;

    const AiEntry *model(const QString &id) const { return find(models, id); }
    const AiEntry *runtime(const QString &id) const { return find(runtimes, id); }

    // An invalid list is refused as a whole (*error says why, the result is
    // empty). localHttp: tests may use a server of their own on 127.0.0.1.
    static AiCatalogue parse(const QByteArray &json, bool localHttp, QString *error);

private:
    static const AiEntry *find(const QList<AiEntry> &list, const QString &id)
    {
        for (const AiEntry &e : list) if (e.id == id) return &e;
        return nullptr;
    }
};
