#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// OpenTimelineIO (.otio, JSON) <-> this program's timelines. Plain Qt Core, no
// GES / QML, so it is unit-tested alone (tests/unit/tst_otio.cpp) and checked
// against the reference library.
//
// What every program understands: tracks, clips with their source in / out,
// gaps, dissolves. Everything else of ours (effects, grade, keyframes, titles,
// exact wipe type, volume ...) travels in metadata["gpu-cine-studio"]: only
// this program reads it back, `notes` says what others will not show.
//
// Media: written as plain absolute paths. The specification says URL, but DaVinci
// Resolve 21 on Linux finds none of the files behind file:// URLs and all of
// them behind plain paths (tried 2026-12-24). Both are read.
//
// Transitions: ours overlap (B starts before A ends, the cut lies
// transitionCutOffset into the overlap); in OTIO the clips meet at the cut and
// in_offset / out_offset say how far the blend reaches before / after it, into
// the media the clips do not show.
namespace OtioFormat {

// `timelines`: [{name, comment, settings: {width, height, fps, fit}, state}] as TimelineStore keeps them; an
//   fps that is not a number falls back to `defaultFps`.
// `media`: a clip's itemPath -> {"duration": seconds, 0 = unknown}.
// One timeline becomes a Timeline, more a SerializableCollection of them.
// Returns {ok, error, json (string), notes: [string]}.
QJsonObject write(const QJsonArray &timelines, const QJsonObject &media, const QString &projectName, double defaultFps);

// `baseDir`: the .otio file's folder (relative media paths).
// Returns {ok, error, timelines: [{name, comment, settings, state}], media: [paths], notes: [string]};
// a clip's sourceItemId is empty (the caller knows the bin). settings without width / height / fit when the file
// is not ours.
QJsonObject read(const QByteArray &json, const QString &baseDir);

} // namespace OtioFormat
