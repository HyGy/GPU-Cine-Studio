#pragma once
#include "AiDownload.h"

#include <QNetworkAccessManager>
#include <QObject>
#include <QVariantList>

// One row of Settings > AI > Models. Made once per model and kept, so the page
// can stay as it is while the state changes.
class AiModelItem : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString modelId READ modelId CONSTANT)
    // name, summary, purpose, version, author, homepage, licence, licenceUrl,
    // attribution, trainingData, files [{name, size}], folder, devices
    Q_PROPERTY(QVariantMap info READ info CONSTANT)
    // "absent" | "downloading" | "checking" | "converting" | "ready" | "damaged" | "failed"
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(bool waiting READ waiting NOTIFY changed)        // downloading, but another one is first
    Q_PROPERTY(bool partial READ partial NOTIFY changed)        // something of it is on the disk, not all
    Q_PROPERTY(double progress READ progress NOTIFY changed)    // 0..1
    Q_PROPERTY(QString progressText READ progressText NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(QString note READ note NOTIFY changed)           // what the last action did
    // What a download would fetch now: [{name, size, host, licence, licenceUrl}], and in all
    Q_PROPERTY(QVariantList toDownload READ toDownload NOTIFY changed)
    Q_PROPERTY(QString downloadSize READ downloadSize NOTIFY changed)
    // The networks with 16-bit numbers, made here from the downloaded ones (HalfPrecision.h):
    // {can, made, original (is there), uses: "half" | "original", size, originalSize,
    //  advised (the original does not fit), advice}
    Q_PROPERTY(QVariantMap half READ half NOTIFY changed)
    // Where it runs: "" = as chosen for all, "gpu" = the GPU of the top bar, a GPU's id, "cpu"
    Q_PROPERTY(QString device READ device NOTIFY changed)
    // "" | "running" | "ok" | "failed" (AiWorkerHost::test)
    Q_PROPERTY(QString testState READ testState NOTIFY changed)
    Q_PROPERTY(QString testText READ testText NOTIFY changed)
public:
    using QObject::QObject;
    QString modelId() const { return m_entry.id; }
    QVariantMap info() const { return m_info; }
    QString state() const { return m_state; }
    bool waiting() const { return m_waiting; }
    bool partial() const { return m_partial; }
    double progress() const { return m_total > 0 ? double(m_done) / double(m_total) : 0; }
    QString progressText() const;
    QString error() const { return m_error; }
    QString note() const { return m_note; }
    QVariantList toDownload() const { return m_toDownload; }
    QString downloadSize() const { return AiStore::sizeText(m_downloadBytes); }
    QVariantMap half() const { return m_half; }
    QString device() const { return m_device; }
    QString testState() const { return m_testState; }
    QString testText() const { return m_testText; }

signals:
    void changed();

private:
    friend class AiModels;
    AiEntry m_entry;
    QVariantMap m_info, m_half;
    QString m_state = QStringLiteral("absent"), m_error, m_note, m_testState, m_testText, m_device;
    bool m_waiting = false, m_partial = false, m_failed = false, m_originals = false;
    qint64 m_done = 0, m_total = 0, m_downloadBytes = 0;
    double m_speed = 0;
    QVariantList m_toDownload;
    std::shared_ptr<std::atomic_bool> m_check;      // a check is running; true = stop it
};

// The AI models the user can download (QML singleton "AiModels"): Settings >
// AI Models. Nothing is downloaded without the user's click, only over https
// from the addresses in models.json, and only files with the right SHA-256
// stay. The requests carry nothing about the user, the machine or the project.
class AiModels : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList models READ models NOTIFY modelsChanged)
    Q_PROPERTY(QString folder READ folder CONSTANT)
    Q_PROPERTY(double usedBytes READ usedBytes NOTIFY usedChanged)
    Q_PROPERTY(QString usedText READ usedText NOTIFY usedChanged)
    // [{id, name}]: "gpu" (as in the top bar), every GPU, "cpu"
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)
    Q_PROPERTY(bool cpuMode READ cpuMode NOTIFY devicesChanged)     // the whole program: then no model gets a GPU
    // Models of 16-bit numbers (BuzzASR) with 8-bit ones: half the memory, faster
    Q_PROPERTY(bool narrow READ narrow WRITE setNarrow NOTIFY devicesChanged)

public:
    explicit AiModels(QObject *parent = nullptr);
    ~AiModels() override;

    QVariantList models() const;
    QString folder() const;
    double usedBytes() const { return double(m_used); }
    QString usedText() const { return AiStore::sizeText(m_used); }

    Q_INVOKABLE void download(const QString &id);   // with its runtimes; goes on from a .part
    Q_INVOKABLE void cancel(const QString &id);     // a download (keeps the .part) or a check
    Q_INVOKABLE void remove(const QString &id);     // and the runtimes no other model needs
    Q_INVOKABLE void check(const QString &id);      // SHA-256 of everything it needs
    // The version with 16-bit numbers: half the size and memory, faster on a GPU.
    Q_INVOKABLE void makeHalf(const QString &id);
    Q_INVOKABLE void removeHalf(const QString &id);
    Q_INVOKABLE void removeOriginal(const QString &id);     // only when the 16-bit one is there
    Q_INVOKABLE void downloadOriginal(const QString &id);   // again
    Q_INVOKABLE void useHalf(const QString &id, bool on);   // settings ai/half/<model>
    Q_INVOKABLE void refresh();                     // another window may have changed the folder
    Q_INVOKABLE QObject *item(const QString &id) const { return find(id); }

    // The choice of the device (settings ai/device/<model or family>).
    QVariantList devices() const;
    bool cpuMode() const { return m_top.isEmpty(); }
    Q_INVOKABLE void setDevice(const QString &id, const QString &device);
    Q_INVOKABLE void setDeviceForAll(const QString &device);
    // The other GPUs of the computer than the one the model runs on now: [{id, name}]; none in CPU mode.
    Q_INVOKABLE QVariantList otherGpus(const QString &id) const;
    // For one piece of work (the usual GPU was full): nothing is saved. "" = as chosen again.
    Q_INVOKABLE void useGpuOnce(const QString &id, const QString &device);
    bool narrow() const;
    void setNarrow(bool on);
    // From BackendManager: aiDevice(), aiDevices().
    void setGpus(const QVariantMap &top, const QVariantList &all);
    // For the code that runs a model: {vendors, deviceId, name}, {} = the CPU.
    QVariantMap deviceFor(const QString &id) const;
    bool isReady(const QString &id) const;
    // The first (or the named) file of a model; "" when the model is not ready.
    Q_INVOKABLE QString filePath(const QString &id, const QString &name = QString()) const;
    // The library of the model's runtime for this device ("cpu", "gpu"), "" = none.
    QString libraryPath(const QString &id, const QString &device) const;
    const AiEntry *entry(const QString &id) const { return m_list.model(id); }
    void setTest(const QString &id, const QString &state, const QString &text);

    // Automated tests (GCS_TEST_API) give their own list with files on a
    // server of their own; with the built-in list they cannot download
    // (unless GCS_AI_REAL_DOWNLOADS=1, for a check by hand). -> "" or the error
    Q_INVOKABLE QString setForTests(const QString &catalogue);

signals:
    void modelsChanged();
    void usedChanged();
    void devicesChanged();
    void filesChanged(const QString &id);   // files of this model came or went

private:
    AiModelItem *find(const QString &id) const;
    static QString deviceKey(const AiEntry &e);
    void readDevice(AiModelItem *it);
    void load(const QByteArray &json, bool localHttp, QString *error);
    void scan(AiModelItem *it);
    void scanAll();
    void readHalf(AiModelItem *it);
    void askVideoMemory();
    double videoMemory(const AiModelItem *it) const;            // MB in all, 0 = not known
    void enqueue(AiModelItem *it);
    void startNext();
    void updateFrom(AiModelItem *it);
    QList<AiDownload::Part> partsOf(const AiEntry &e) const;    // the model, then its runtimes

    AiCatalogue m_list;
    QVariantMap m_top;
    QVariantList m_gpus;
    QHash<QString, QString> m_once;         // model -> device, useGpuOnce()
    double m_nvidiaMemory = 0;              // MB
    double m_testMemory = 0;
    bool m_nvidiaAsked = false;
    QList<AiModelItem *> m_items;
    QNetworkAccessManager m_net;
    QStringList m_queue;                    // first = being downloaded
    std::unique_ptr<AiDownload> m_download;
    qint64 m_used = 0;
    bool m_builtIn = true;
};
