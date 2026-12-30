#pragma once
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

class AiModels;

// The Clean Voice effect: takes noise (wind, water, engines) out from behind a voice. Its cleaned
// sound is made once for a whole recording, in a process of its own on the CPU (VoiceWorker.h), and
// kept in the project's cache; the effect (gcsvoice) mixes it over the original. So playing costs
// nothing, Strength works at once, and an export sounds as the timeline does.
//
// The files: <project>/.cache/clean-voice/<n>/<name>_<hash>.wav, 1000 in a folder. The hash is of the
// recording's path, size and time and of the model: a changed recording is done again.
//
// QML singleton "CleanVoice". What needs a file asks for it by itself: resolved() is on the way of
// every clip list to an engine. Main thread.
class CleanVoice : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)       // for bindings with state()
    Q_PROPERTY(QString running READ running NOTIFY changed)     // the recording being cleaned, "" = none
    Q_PROPERTY(double progress READ progress NOTIFY changed)    // 0..1
    Q_PROPERTY(int waiting READ waiting NOTIFY changed)
public:
    static constexpr const char *kType = "cleanvoice";
    static constexpr const char *kModel = "clean-voice";

    explicit CleanVoice(AiModels *models, QObject *parent = nullptr);
    ~CleanVoice() override;

    int revision() const { return m_revision; }
    QString running() const { return m_file; }
    double progress() const { return m_progress; }
    int waiting() const { return int(m_queue.size()); }

    // "ready" | "running" | "waiting" | "failed" (see why()) | "no-model" | "" (no recording, or nothing asked yet)
    Q_INVOKABLE QString state(const QString &file) const;
    Q_INVOKABLE QString why(const QString &file) const;
    Q_INVOKABLE void request(const QString &file);
    // The waveform of the cleaned sound, a file as WaveformGenerator reads it, beside the sound. "" =
    // not there yet; it is made then, and revision tells when it is.
    Q_INVOKABLE QString waveform(const QString &file);
    Q_INVOKABLE void retry(const QString &file);
    Q_INVOKABLE void cancelAll();
    Q_INVOKABLE void open(const QString &projectDir);
    // Settings > AI > Models, "Test"
    Q_INVOKABLE void test(const QString &modelId);
    Q_INVOKABLE void shutdown();

    // The effects of a clip of `file` with the cleaned sound's path written into every Clean Voice
    // ("" when it is not there yet: the original is heard, and it is asked for).
    static QString resolved(const QString &effects, const QString &file, const QString &projectDir);
    // The recordings of a clip list whose Clean Voice is switched on and has no sound yet.
    static QStringList missing(const QVariantList &clips, const QString &projectDir);

    // Only with GCS_TEST_API: another program instead of the model.
    Q_INVOKABLE void setForTests(const QString &program);

signals:
    void changed();
    void ready(const QString &file);        // the clip lists must go to the engines again
    void failed(const QString &file, const QString &why);

private:
    static QString key(const QString &file);
    static QString find(const QString &projectDir, const QString &file);
    QString program() const;
    void next();
    void start(const QJsonObject &request);
    void read();
    void end(const QString &error);
    void stop();
    void tidy();
    void touch() { ++m_revision; emit changed(); }

    AiModels *m_models;
    QProcess *m_proc = nullptr;
    QByteArray m_buffer;
    QString m_dir, m_file, m_target, m_testModel, m_testProgram;
    QStringList m_queue;
    QSet<QString> m_drawing;                // waveforms being made (or that could not be)
    QHash<QString, QString> m_waveforms;    // recording -> the file, for the many clips that ask
    QHash<QString, QString> m_failed;       // recording -> why
    double m_progress = 0;
    int m_revision = 0;
};
