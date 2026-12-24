#include "FileWatch.h"

#include <QDateTime>
#include <QFileInfo>
#include <QSet>

FileWatch::FileWatch(QObject *parent)
    : QObject(parent)
{
    m_settle.setSingleShot(true);
    m_settle.setInterval(300);
    connect(&m_settle, &QTimer::timeout, this, &FileWatch::check);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_settle, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_settle, qOverload<>(&QTimer::start));
}

QString FileWatch::stamp(const QString &path)
{
    const QFileInfo f(path);
    return f.isFile() ? QStringLiteral("%1 %2 %3").arg(f.size()).arg(f.lastModified().toMSecsSinceEpoch())
                            .arg(f.metadataChangeTime().toMSecsSinceEpoch())
                      : QString();
}

void FileWatch::setPaths(const QStringList &paths)
{
    QHash<QString, QString> now;
    for (const QString &p : paths)
        if (!p.isEmpty()) now.insert(p, m_stamps.contains(p) ? m_stamps.value(p) : stamp(p));
    m_stamps = now;
    rearm();
}

void FileWatch::rearm()
{
    QSet<QString> want;
    for (auto it = m_stamps.constBegin(); it != m_stamps.constEnd(); ++it) {
        const QFileInfo f(it.key());
        if (f.isFile()) want.insert(it.key());
        if (QFileInfo(f.absolutePath()).isDir()) want.insert(f.absolutePath());
    }
    QStringList drop;
    for (const QString &p : m_watcher.files() + m_watcher.directories())
        if (!want.remove(p)) drop << p;
    if (!drop.isEmpty()) m_watcher.removePaths(drop);
    if (!want.isEmpty()) m_watcher.addPaths(QStringList(want.cbegin(), want.cend()));
}

void FileWatch::check()
{
    QStringList out;
    for (auto it = m_stamps.begin(); it != m_stamps.end(); ++it) {
        const QString s = stamp(it.key());
        if (s == it.value()) continue;
        it.value() = s;
        out << it.key();
    }
    rearm();
    if (!out.isEmpty()) emit changed(out);
}
