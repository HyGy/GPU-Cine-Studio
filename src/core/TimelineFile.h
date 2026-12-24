#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// Our own timeline file (.gpucst, JSON) and the timelines of another project
// (.gpucs, only ever read). Plain Qt Core, unit-tested alone
// (tests/unit/tst_timelinefile.cpp).
//
// {"format": "gpu-cine-studio-timelines", "version": "1.0", "project": name,
//  "timelines": [{id, inner, name, comment, settings, state}],   as TimelineStore keeps them;
//                inner: not chosen, only there for the ones that use it
//  "bin": [...],     the used sources as ProjectBinModel::toJson() writes them, in their folders,
//                    each file with relativePath (to the project's folder) and fileSize added
//  "files": [{ref, path, relativePath, size, data}]}   files the effects name (LUTs, overlay images);
//                    ref: as written in the effect; data (base64): only when embedded
namespace TimelineFile {

// project: {name, dir, timelines: [{id, name, comment, settings, state}], bin}.
// The timelines `ids` and every timeline inside them. embed: with the small files the effects use.
// Returns {ok, error, json (string), notes: [string]}.
QJsonObject write(const QJsonObject &project, const QStringList &ids, bool embed);

// Either kind of file, checked and with the sources looked up: where they were, else at the same
// place relative to `baseDir` (the file's folder) or `projectDir` (the open project's).
// Returns {ok, error, project, timelines: [{key, inner, name, comment, settings, state}], bin, files,
//          media: [paths], notes: [string]}.
QJsonObject read(const QByteArray &json, const QString &baseDir, const QString &projectDir = QString());

// What to add to a project for the timelines `keys` of a file (read()'s result) and those inside them.
// target: {dir, bin, names: [the timelines' names], nextId}.
// Every id is new; a source the project has is not added again; embedded files that are nowhere
// on disk are written to <dir>/Imported files.
// Returns {ok, error, timelines: [{id, inner, name, comment, settings, state}], nextId,
//          bin: [{parent: folder id or "", item}] (in this order), notes: [string]}.
QJsonObject plan(const QJsonObject &file, const QStringList &keys, const QJsonObject &target);

} // namespace TimelineFile
