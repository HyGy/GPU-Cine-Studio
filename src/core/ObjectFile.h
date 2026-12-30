#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>

// The objects of a project's recordings (ObjectStore.qml), in a file of their own beside their masks:
// <project>/masks/objects.json. It is written at every change, not when the project is saved: a mask
// that took minutes must not depend on that. The projects of one folder share it.
//   { "version": 1, "objects": [...], "tracking": {media, id, file} }
// tracking: a tracking that is running, and the mask file it writes now and then (MaskTracker). When
// it is still there at the next start, the program ended on the way: that file is taken as it is.
namespace ObjectFile {

QString path(const QString &projectDir);

// The objects. inProject: those in a project file of before, added when the file does not know them.
// own: the project that is being opened (else one that is only looked at): what a tracking left is
// taken, and a damaged file is put aside. problem: what the user should know, "" = nothing.
QJsonArray read(const QString &projectDir, const QJsonArray &inProject, bool own, QString *problem = nullptr);

// "" or why not. seen: ids this window has had; what the file has besides them is another window's
// and stays. Those of `objects` are added to it.
QString write(const QString &projectDir, const QJsonArray &objects, const QJsonObject &tracking, QSet<QString> *seen);

}
