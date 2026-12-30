#ifndef TIMELINECLIP_H
#define TIMELINECLIP_H

#include <QString>
#include <QVariantList>

// One clip of a timeline as the engines get it from the QML clip list
// (ClipBuilder::fromMap()). Plain data, no GES.
struct TimelineClip {
    QString clipId;
    QString itemPath;
    QString trackId;
    double startTime = 0.0;
    double durationSeconds = 0.0;
    double sourceOffset = 0.0;  // where its media begins, in the media's own time
    double speed = 1.0;         // 2 = twice as fast: durationSeconds shows speed * durationSeconds of media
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
    // clipKind "timeline": another timeline as one clip (NestedSource.h). Its
    // clips, as maps like this one, with trackVolume/trackPan and without those
    // on hidden or muted tracks.
    QVariantList nestedClips;

    bool isTitle() const { return clipKind == QLatin1String("title"); }
    // the part a Track Between node cuts out of another clip (TrackBetween.h), only in the engines' lists
    bool isCut() const { return clipKind == QLatin1String("cut"); }
    bool isNested() const { return clipKind == QLatin1String("timeline"); }
};

#endif // TIMELINECLIP_H
