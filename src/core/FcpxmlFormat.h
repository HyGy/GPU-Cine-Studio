#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// Final Cut Pro XML (.fcpxml) <-> this program's timelines. Plain Qt Core,
// unit-tested alone (tests/unit/tst_fcpxml.cpp).
//
// Written: version 1.9. It is the first one with <media-rep>, which every later
// version keeps, and the oldest that is read by everything current: Final Cut
// Pro 10.4.9 and later, DaVinci Resolve 17.4 and later. Read: any 1.x.
//
// Kept: clips, tracks, source in / out, dissolves, clip and track volume (dB),
// hidden / muted tracks, timelines inside timelines (compound clips: <media>
// with a <sequence>, used by <ref-clip>). Everything else is left out, `notes`
// says what. Position and zoom too: Apple's text gives the scale in percent, its
// DTD as a factor, and neither says how a source of another shape is meant.
//
// Shape: the lowest video track is the primary storyline (gaps where it is
// empty), the others are connected to it: video track n in lane n-1, audio
// track n in lane -n. A picture whose linked sound is cut the same way on the
// track of the same number is one element with both.
namespace FcpxmlFormat {

// As OtioFormat::write(); media: itemPath -> {duration (s), width, height, fps, hasVideo, hasAudio}, all optional.
// Returns {ok, error, xml (string), notes: [string]}.
QJsonObject write(const QJsonArray &timelines, const QJsonObject &media, const QString &projectName, double defaultFps);

// As OtioFormat::read().
QJsonObject read(const QByteArray &xml, const QString &baseDir);

} // namespace FcpxmlFormat
