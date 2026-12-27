#pragma once
#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

// The parts of a problem report that need nothing but Qt Core.
namespace ReportFiles {

// Takes out what says who the user is: the home folder becomes ~, the names of the
// user and the machine <user> and <host>; keys, passwords and e-mail addresses go.
QString redacted(QString text, const QString &home, const QString &user, const QString &host);

// A .zip with these files (name, contents).
QByteArray zip(const QList<QPair<QString, QByteArray>> &files);

} // namespace ReportFiles
