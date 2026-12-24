#ifndef FILEWATCH_H
#define FILEWATCH_H

#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QTimer>

// Tells when one of a few files is written, replaced (a program that saves to
// a new file and renames it), deleted or there again. The folders are watched
// too: QFileSystemWatcher forgets a file that was replaced. check() looks at
// once, for file systems that report nothing (network drives).
class FileWatch : public QObject {
    Q_OBJECT
public:
    explicit FileWatch(QObject *parent = nullptr);
    Q_INVOKABLE void setPaths(const QStringList &paths);     // the present state of new ones counts as known
    Q_INVOKABLE void check();

signals:
    void changed(const QStringList &paths);

private:
    static QString stamp(const QString &path);
    void rearm();
    QFileSystemWatcher m_watcher;
    QHash<QString, QString> m_stamps;       // path -> size and time, "" = not there
    QTimer m_settle;                        // a save is several notices
};

#endif
