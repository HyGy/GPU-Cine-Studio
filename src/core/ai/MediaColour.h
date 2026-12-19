#ifndef MEDIACOLOUR_H
#define MEDIACOLOUR_H

#include <QJsonObject>
#include <QString>

// Colour-relevant facts about a media file for the MCP read tools (get_bin_item,
// get_clip), read through GStreamer only (GstDiscoverer: stream caps + tags).
// Results are cached per path (size + mtime checked), so a repeated call is free.
//
// probe() returns
//   { "colour": null | { colorimetry, primaries, transfer, matrix, range,
//                        primariesIso, transferIso, matrixIso,
//                        bitDepthLuma, bitDepthChroma, chromaFormat, pixelFormat, profile },
//     "tags":   { cameraMake, cameraModel, creationTime, encoder, comment, commentFields,
//                 application }   (every member null when the file has no such tag)
//     "probed": bool }            (false: file missing / unreadable)
// "colour" is null for files without a video stream. Individual colour members
// are null when the stream's caps do not carry them (then the camera / codec
// default applies: nothing is guessed here).
namespace MediaColour {

QJsonObject probe(const QString &localPath);

// Test seam / unit use: the pure caps -> colour part and the tag parsing.
QString rangeName(int gstVideoColorRange);

} // namespace MediaColour

#endif
