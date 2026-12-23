#ifndef TIMELINECLIP_H
#define TIMELINECLIP_H

#include <QString>

// One clip of a timeline as the engines get it from the QML clip list
// (ClipBuilder::fromMap()). Plain data, no GES.
struct TimelineClip {
    QString clipId;
    QString itemPath;
    QString trackId;
    double startTime = 0.0;
    double durationSeconds = 0.0;
    double sourceOffset = 0.0;
    bool hasVideo = true;
    bool hasAudio = true;
    double trackVolume = 1.0;   // linear track gain, 1.0 = unchanged
    double trackPan = 0.0;      // -1 left .. +1 right, 0.0 = unchanged
    bool hasTransition = false;
    double transitionDuration = 0.0;
    QString transitionType;
    uint transitionBorder = 0;      // wipe softness (GES "border")
    bool transitionInvert = false;  // wipe direction (GES "invert")
    QString effects;
    // "" / "media" = file-backed clip; "title" = generated text clip
    // (no itemPath at all). titleParams is a JSON object string of
    // GES title-source child properties - see TitleClips.h.
    QString clipKind;
    QString titleParams;

    bool isTitle() const { return clipKind == QLatin1String("title"); }
};

#endif // TIMELINECLIP_H
