#pragma once
#include "AiCatalogue.h"

// Where downloaded models and runtimes are kept, and what is known about them:
//   <data>/gpu-cine-studio/{models,runtimes}/<id>/<version>/
//     <files>, <file>.part while it is being downloaded, installed.json,
//     half/<files>, half/installed.json: the networks with 16-bit numbers, made here
// installed.json is written last: a folder without it is unfinished.
namespace AiStore {

struct Installed {
    enum State { Absent, Ready, Damaged } state = Absent;
    QList<AiFile> files;        // name, size, sha256 of what is there (no urls)
    QStringList damaged;        // found bad by a check
    QList<AiFile> halves;       // the networks with 16-bit numbers, when they were made
    QStringList replaced;       // files that were deleted because their 16-bit one is enough
};

QString modelsDir();
QString runtimesDir();
QString lockDir();
QString folder(const AiEntry &e, bool isRuntime);

Installed read(const AiEntry &e, const QString &folder);        // looks at names and sizes only
bool write(const AiEntry &e, const QString &folder, const Installed &what);

QString halfFolder(const QString &folder);
bool writeHalves(const QString &folder, const QList<AiFile> &files);

qint64 bytesIn(const QString &folder);      // links are not followed
void removeFolder(const QString &folder);   // and its parent when that is empty then
QString sizeText(qint64 bytes);             // "53.6 MB"
}
