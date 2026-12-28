#include "AiDownload.h"
#include "AiArchive.h"

#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QThread>

namespace {
constexpr qint64 kSpareDisk = 100LL * 1000 * 1000;      // stays free

bool hashFile(const QString &path, QCryptographicHash *hash, const std::atomic_bool &cancel)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QByteArray buf(1024 * 1024, Qt::Uninitialized);
    for (;;) {
        const qint64 n = f.read(buf.data(), buf.size());
        if (n < 0 || cancel.load()) return false;
        if (n == 0) return true;
        hash->addData(QByteArrayView(buf.constData(), n));
    }
}
}

AiDownload::AiDownload(const QList<Part> &parts, QNetworkAccessManager *net, QObject *parent)
    : QObject(parent), m_parts(parts), m_net(net), m_locks(std::make_shared<Locks>()),
      m_cancel(std::make_shared<std::atomic_bool>(false))
{
    m_show.setSingleShot(true);
    m_show.setInterval(100);
    connect(&m_show, &QTimer::timeout, this, &AiDownload::progress);
}

AiDownload::~AiDownload() { cancel(); }

void AiDownload::cancel()
{
    m_over = true;
    m_show.stop();
    m_cancel->store(true);
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    m_out.close();
    m_locks.reset();        // (work still running in the background keeps them until it ends)
}

void AiDownload::fail(const QString &why)
{
    if (m_over) return;
    cancel();
    emit finished(why);
}

void AiDownload::setChecking(bool on)
{
    m_checking = on;
    emit progress();
}

// Hashing and unpacking never run on the UI thread. `work` must not touch this
// object: it may be gone by then.
void AiDownload::background(std::function<void()> work, std::function<void()> then)
{
    auto locks = m_locks;
    QThread *t = QThread::create([work, locks]() { work(); });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    connect(t, &QThread::finished, this, [this, then]() { if (!m_over) then(); });
    t->start(QThread::LowPriority);
}

void AiDownload::start()
{
    const QString busy = QStringLiteral("%1 is being downloaded in another window of the program.");
    QDir().mkpath(AiStore::lockDir());
    QList<Part> missing;
    qint64 disk = 0;
    for (Part p : std::as_const(m_parts)) {
        auto lock = std::make_unique<QLockFile>(AiStore::lockDir() + QLatin1Char('/') + p.entry.id + QStringLiteral(".lock"));
        lock->setStaleLockTime(0);      // stale only when its program is gone
        if (!lock->tryLock(0)) {
            fail(lock->error() == QLockFile::LockFailedError ? busy.arg(p.entry.name)
                 : QStringLiteral("Cannot write to ") + AiStore::lockDir());
            return;
        }
        const AiStore::Installed there = AiStore::read(p.entry, p.folder);
        const bool ready = there.state == AiStore::Installed::Ready;
        if (ready && (!p.originals || there.replaced.isEmpty())) continue;      // the lock is given back here
        if (ready) {                                        // it stays usable meanwhile
            p.kept = there.files;
            p.entry.files.removeIf([&there](const AiFile &f) { return !there.replaced.contains(f.name); });
        }
        m_locks->push_back(std::move(lock));
        if (!QDir().mkpath(p.folder)) { fail(QStringLiteral("Cannot write to ") + p.folder); return; }
        for (const QString &bad : there.damaged) QFile::remove(p.folder + QLatin1Char('/') + QFileInfo(bad).fileName());
        if (!ready) QFile::remove(p.folder + QStringLiteral("/installed.json"));
        for (const AiFile &f : p.entry.files) {
            const QString whole = p.folder + QLatin1Char('/') + f.name, part = whole + QStringLiteral(".part");
            // a complete file of an unfinished folder is checked again
            if (QFile::exists(whole)) { QFile::remove(part); QFile::rename(whole, part); }
            if (QFileInfo(part).size() > f.size) QFile::remove(part);
            disk += f.size - QFileInfo(part).size();
        }
        m_total += p.entry.downloadSize();
        disk += p.entry.unpackedSize;
        missing << p;
    }
    m_parts = missing;
    QStorageInfo volume(AiStore::lockDir());
    if (!m_parts.isEmpty() && volume.isValid() && volume.bytesAvailable() < disk + kSpareDisk) {
        fail(QStringLiteral("Not enough free disk space: %1 needed, %2 free.")
             .arg(AiStore::sizeText(disk + kSpareDisk), AiStore::sizeText(volume.bytesAvailable())));
        return;
    }
    emit progress();
    next();
}

void AiDownload::next()
{
    if (m_part >= m_parts.size()) {
        m_over = true;
        m_show.stop();
        m_locks.reset();
        emit finished(QString());
    } else if (m_file >= m_parts[m_part].entry.files.size()) {
        install();
    } else {
        openFile();
    }
}

void AiDownload::openFile()
{
    m_hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    m_restarted = false;
    m_out.setFileName(path(file().name) + QStringLiteral(".part"));
    // Unbuffered: what has arrived is on the disk also when the program ends hard.
    if (!m_out.open(QIODevice::ReadWrite | QIODevice::Append | QIODevice::Unbuffered)) {
        fail(QStringLiteral("Cannot write to ") + m_parts[m_part].folder);
        return;
    }
    m_have = m_out.size();
    m_done += m_have;
    if (m_have == 0) { request(); return; }
    // the SHA-256 of what is there already
    auto ok = std::make_shared<bool>(false);
    const QString p = m_out.fileName();
    setChecking(true);
    background([ok, p, hash = m_hash, cancel = m_cancel]() { *ok = hashFile(p, hash.get(), *cancel); },
               [this, ok]() {
        setChecking(false);
        if (!*ok) fail(QStringLiteral("Cannot read ") + m_out.fileName());
        else if (m_have == file().size) verify();
        else request();
    });
}

void AiDownload::request()
{
    QNetworkRequest rq{QUrl(file().url)};
    rq.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("gpu-cine-studio"));
    rq.setRawHeader("Accept-Encoding", "identity");
    rq.setRawHeader("Accept-Language", "en");       // Qt would send the user's language
    const qint64 from = qMax<qint64>(file().offset, 0) + m_have;
    if (file().offset >= 0) rq.setRawHeader("Range", "bytes=" + QByteArray::number(from) + '-' + QByteArray::number(file().offset + file().size - 1));
    else if (m_have > 0) rq.setRawHeader("Range", "bytes=" + QByteArray::number(from) + '-');
    rq.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    rq.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    rq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);   // never https -> http
    rq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);     // one big file: nothing to gain
    rq.setTransferTimeout(30000);       // nothing arrives for this long
    m_accepted = false;
    m_clock.start();
    m_clockBytes = m_done;
    m_speed = 0;
    m_reply = m_net->get(rq);
    m_reply->setReadBufferSize(1024 * 1024);
    connect(m_reply, &QNetworkReply::readyRead, this, &AiDownload::readReply);
    connect(m_reply, &QNetworkReply::finished, this, &AiDownload::replyFinished);
}

void AiDownload::readReply()
{
    if (!m_reply || m_over) return;
    if (!m_accepted) {
        const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 206 && (m_have > 0 || file().offset >= 0)) {
            static const QRegularExpression re(QStringLiteral("^bytes (\\d+)-"));
            const auto m = re.match(QString::fromLatin1(m_reply->rawHeader("Content-Range")));
            if (!m.hasMatch() || m.captured(1).toLongLong() != qMax<qint64>(file().offset, 0) + m_have) {
                fail(QStringLiteral("The server sent a wrong part of the file."));
                return;
            }
        } else if (status == 200 && file().offset >= 0) {
            fail(QStringLiteral("%1 does not send a part of a file.").arg(m_reply->url().host()));
            return;
        } else if (status == 200) {
            if (m_have > 0) {           // the server does not do ranges: from the start
                m_done -= m_have;
                m_have = 0;
                m_clockBytes = m_done;
                m_hash->reset();
                if (!m_out.resize(0)) { fail(QStringLiteral("Cannot write to ") + m_out.fileName()); return; }
            }
        } else {
            return;                     // an error page: replyFinished() reports it
        }
        m_accepted = true;
    }
    while (m_reply && m_reply->bytesAvailable() > 0) {
        const QByteArray data = m_reply->read(256 * 1024);
        if (data.isEmpty()) break;
        if (m_have + data.size() > file().size) {
            m_out.remove();
            fail(QStringLiteral("%1 is bigger than it should be. It was deleted.").arg(file().name));
            return;
        }
        if (m_out.write(data) != data.size()) {
            fail(QStringLiteral("Cannot write to %1: %2").arg(m_out.fileName(), m_out.errorString()));
            return;
        }
        m_hash->addData(data);
        m_have += data.size();
        m_done += data.size();
    }
    const qint64 ms = m_clock.elapsed();
    if (ms >= 500) {
        const double now = double(m_done - m_clockBytes) * 1000 / double(ms);
        m_speed = m_speed > 0 ? m_speed * 0.6 + now * 0.4 : now;
        m_clockBytes = m_done;
        m_clock.restart();
    }
    if (!m_show.isActive()) m_show.start();
}

void AiDownload::replyFinished()
{
    if (!m_reply || m_over) return;
    readReply();                        // the last bytes
    if (!m_reply || m_over) return;
    QNetworkReply *r = m_reply;
    m_reply = nullptr;
    r->deleteLater();
    if (m_have == file().size && m_accepted) { verify(); return; }

    const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 416 && !m_restarted) {    // the .part does not fit the file
        m_restarted = true;
        m_done -= m_have;
        m_have = 0;
        m_hash->reset();
        m_out.resize(0);
        request();
        return;
    }
    const QString host = r->url().host();
    if (status >= 400)
        fail(QStringLiteral("%1 answered with error %2.").arg(host).arg(status));
    else if (m_accepted)
        fail(QStringLiteral("The connection to %1 was lost. Resume goes on from here.").arg(host));
    else if (r->error() == QNetworkReply::SslHandshakeFailedError)
        fail(QStringLiteral("No secure connection to %1: %2").arg(host, r->errorString()));
    else
        fail(QStringLiteral("No connection to %1. Is there an internet connection?").arg(host));
}

void AiDownload::verify()
{
    m_out.close();
    const QString whole = path(file().name);
    if (QString::fromLatin1(m_hash->result().toHex()) != file().sha256) {
        QFile::remove(m_out.fileName());
        fail(QStringLiteral("%1 is not the file it should be (wrong SHA-256). It was deleted.").arg(file().name));
        return;
    }
    QFile::remove(whole);
    if (!QFile::rename(m_out.fileName(), whole)) { fail(QStringLiteral("Cannot write to ") + whole); return; }
    ++m_file;
    next();
}

// Every file of this part is there and checked.
void AiDownload::install()
{
    const Part p = m_parts[m_part];
    const auto done = [this, p](const AiStore::Installed &what) {
        if (!AiStore::write(p.entry, p.folder, what)) { fail(QStringLiteral("Cannot write to ") + p.folder); return; }
        ++m_part;
        m_file = 0;
        next();
    };
    if (!p.isRuntime) {
        done({AiStore::Installed::Ready, p.kept.isEmpty() ? p.entry.files : p.kept, {}, {}, {}});
        return;
    }
    struct Unpacked { QString error; AiStore::Installed what; };
    auto u = std::make_shared<Unpacked>();
    setChecking(true);
    background([u, p, cancel = m_cancel]() {
        const QDir dir(p.folder);
        QStringList archives;
        for (const AiFile &f : p.entry.files) archives << f.name;
        // left from an unpacking that was interrupted
        for (const QString &old : dir.entryList(QDir::Files | QDir::System | QDir::Hidden))
            if (!archives.contains(old)) QFile::remove(dir.filePath(old));
        for (const QString &a : std::as_const(archives)) {
            const auto r = AiArchive::extract(dir.filePath(a), p.folder, p.entry.take, qMax<qint64>(p.entry.unpackedSize * 4, 1000000), cancel.get());
            u->error = r.error;
            if (!u->error.isEmpty()) return;
            for (const QString &name : r.files) {
                const QFileInfo fi(dir.filePath(name));
                if (fi.isSymLink()) continue;
                QCryptographicHash hash(QCryptographicHash::Sha256);
                if (!hashFile(fi.filePath(), &hash, *cancel)) { u->error = QStringLiteral("Cannot read ") + name; return; }
                AiFile f;
                f.name = name;
                f.size = fi.size();
                f.sha256 = QString::fromLatin1(hash.result().toHex());
                u->what.files << f;
            }
        }
        if (!QFileInfo(dir.filePath(p.entry.library)).isFile()) {
            u->error = QStringLiteral("%1 is not in the archive.").arg(p.entry.library);
            return;
        }
        for (const QString &a : std::as_const(archives)) QFile::remove(dir.filePath(a));
    }, [this, u, done]() {
        setChecking(false);
        if (u->error.isEmpty()) done(u->what);
        else fail(u->error);
    });
}
