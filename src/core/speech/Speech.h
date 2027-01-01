#pragma once
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

class AiModels;

// Speech recognition for the Transcript tab, and the transcripts' files. QML
// singleton "Speech"; what is shown and undone is in TranscriptStore.qml.
//
// One file at a time, in a process of its own (SpeechWorker.h) that ends with
// the work, so the video memory is free again. It runs on the GPU chosen
// for the model (AiModels::deviceFor); on the CPU nothing of the GPU is opened. When the GPU fails, the
// same file is done on the processor, from the start, and `note` says so.
//
// whisper.cpp itself comes with the program (scripts/build-whisper.sh), and so
// does TinyASR (scripts/build-tinyasr.sh), which only runs on the processor; the
// models are downloaded in Settings > AI > Models.
//
// A transcript is <project>/transcripts/<000>/<clip>_<hash of its path>.json:
// {version: 1, file, size, lang, model, done, lines: [{s, e, text, edited}]}.
// It is written when it changes, not with the project. A clip that was moved is
// found by its name and size.
class Speech : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)          // whisper.cpp is there
    Q_PROPERTY(QString running READ running NOTIFY changed)     // the file, "" = none
    Q_PROPERTY(QString stage READ stage NOTIFY changed)         // "Reading the sound" ...
    Q_PROPERTY(QString device READ device NOTIFY changed)       // it runs on: the GPU's name or "the CPU"
    Q_PROPERTY(double progress READ progress NOTIFY changed)    // 0..1
    Q_PROPERTY(QVariantList languages READ languages CONSTANT)  // [{code, name}], the first = detect
public:
    explicit Speech(AiModels *models, QObject *parent = nullptr);
    ~Speech() override { shutdown(); }

    bool available() const { return !libraryDir().isEmpty(); }
    QString running() const { return m_file; }
    QString stage() const { return m_stage; }
    QString device() const { return m_file.isEmpty() ? QString() : m_onGpu ? m_device.value(QStringLiteral("name")).toString() : QStringLiteral("the CPU"); }
    double progress() const { return m_progress; }
    QVariantList languages() const;

    // -> "" or why not. language: "" = detect
    Q_INVOKABLE QString start(const QString &file, const QString &modelId, const QString &language);
    Q_INVOKABLE void cancel();
    // Settings > AI > Models, "Test": a second of silence; AiModels shows the answer.
    Q_INVOKABLE void test(const QString &modelId);
    Q_INVOKABLE void shutdown();

    // ---- the files
    Q_INVOKABLE void open(const QString &projectDir);
    Q_INVOKABLE bool copyTo(const QString &newProjectDir);
    Q_INVOKABLE QString plainPath(const QString &path) const;   // the name a file's text goes by
    Q_INVOKABLE bool has(const QString &file);                  // without reading it
    Q_INVOKABLE QStringList files();                            // those with a text
    // As an entry of CacheManager::cacheUsage, one child for each file.
    Q_INVOKABLE QVariantMap usage();
    Q_INVOKABLE QVariantMap load(const QString &file);          // {} = none
    Q_INVOKABLE bool save(const QString &file, const QVariantMap &text);    // {} deletes it
    Q_INVOKABLE QVariantMap readSubtitles(const QString &path, bool keepRows = false) const;       // {ok, message | lines}
    Q_INVOKABLE QString writeSubtitles(const QString &path, const QVariantList &lines) const;   // "" or why not

    // Only with GCS_TEST_API: another program instead of the worker.
    Q_INVOKABLE void setForTests(const QString &program) { if (!qEnvironmentVariableIsEmpty("GCS_TEST_API")) m_testProgram = program; }

signals:
    void changed();
    void lines(const QString &file, const QVariantList &lines);
    void language(const QString &file, const QString &code);
    void bits(const QString &file, int bits);       // of the numbers the model works with
    void restarted(const QString &file);            // its lines so far do not count
    void finished(const QString &file, bool ok, const QString &note);   // note: why not, or what to know

private:
    QString libraryDir(bool tiny = false) const;
    QString missing(const QString &modelId) const;      // what the program lacks for it, "" = nothing
    void run(bool gpu);
    void read();
    void answer(const QJsonObject &o);
    void gone(const QString &how, bool gpu);
    void end();
    void stop();
    void scan();
    QString pathFor(const QString &file) const;

    AiModels *m_models;
    QVariantMap m_device;
    QProcess *m_proc = nullptr;
    QByteArray m_buffer;
    QString m_file, m_model, m_language, m_stage, m_note, m_testModel, m_testProgram;
    double m_progress = 0;
    bool m_onGpu = false;

    QString m_dir;
    bool m_scanned = false;
    QHash<QString, QString> m_byPath, m_byName;     // file | "name|size" -> .json
};
