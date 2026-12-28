#pragma once
#include "AiStore.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

class QLockFile;
class QNetworkReply;

// Brings one model and the runtimes it needs onto the disk: download (goes on
// from a .part), check of size and SHA-256, unpacking, installed.json. Lives
// for one download; `finished` comes exactly once, unless it is cancelled.
class AiDownload : public QObject {
    Q_OBJECT
public:
    // originals: also the files that were deleted because their 16-bit one is enough
    struct Part { AiEntry entry; bool isRuntime = false; QString folder; bool originals = false; QList<AiFile> kept; };

    AiDownload(const QList<Part> &parts, QNetworkAccessManager *net, QObject *parent = nullptr);
    ~AiDownload() override;

    void start();
    void cancel();          // keeps the .part files; no signal follows
    qint64 total() const { return m_total; }
    qint64 done() const { return m_done; }
    double speed() const { return m_speed; }    // bytes per second, 0 = not known yet
    bool checking() const { return m_checking; }

signals:
    void progress();
    void finished(const QString &error);        // "" = everything is installed

private:
    using Locks = std::vector<std::unique_ptr<QLockFile>>;

    void next();
    void openFile();
    void request();
    void readReply();
    void replyFinished();
    void verify();
    void install();
    void fail(const QString &why);
    void setChecking(bool on);
    void background(std::function<void()> work, std::function<void()> then);
    const AiFile &file() const { return m_parts[m_part].entry.files[m_file]; }
    QString path(const QString &name) const { return m_parts[m_part].folder + QLatin1Char('/') + name; }

    QList<Part> m_parts;
    QNetworkAccessManager *m_net;
    QPointer<QNetworkReply> m_reply;
    std::shared_ptr<Locks> m_locks;
    std::shared_ptr<std::atomic_bool> m_cancel;
    std::shared_ptr<QCryptographicHash> m_hash;
    QFile m_out;
    int m_part = 0, m_file = 0;
    qint64 m_total = 0, m_done = 0, m_have = 0;     // m_have: of the current file
    bool m_accepted = false, m_restarted = false, m_checking = false, m_over = false;
    QElapsedTimer m_clock;
    QTimer m_show;          // progress(): at most ten times a second
    qint64 m_clockBytes = 0;
    double m_speed = 0;
};
