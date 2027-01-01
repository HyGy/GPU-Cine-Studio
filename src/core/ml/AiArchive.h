#pragma once
#include <QString>
#include <QStringList>
#include <atomic>

// Unpacks chosen files of a downloaded .tar.gz or .zip (a .whl is a zip).
// Nothing in the archive decides where a file is written: only the last part
// of a name is used, directly in the target folder, and one unsafe entry
// anywhere refuses the whole archive.
namespace AiArchive {

// Not absolute, no "..", no control characters.
bool isSafeName(const QString &name);
// The link's target stays inside the folder the archive would unpack to.
bool isSafeLink(const QString &name, const QString &target);

struct Result {
    QString error;          // "" = fine
    QStringList files;      // names written into destDir (links included)
};
// take: wildcards for the names in the archive ("*" does not match "/").
// maxBytes: limit for everything unpacked, against a "bomb".
Result extract(const QString &archive, const QString &destDir, const QStringList &take,
               qint64 maxBytes, const std::atomic_bool *cancel = nullptr);

// The contents of a .gz file; empty and *error when it is damaged or bigger than maxBytes.
QByteArray gunzip(const QString &path, qint64 maxBytes, QString *error);
}
