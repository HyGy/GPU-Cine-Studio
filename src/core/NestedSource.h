#ifndef NESTEDSOURCE_H
#define NESTEDSOURCE_H

#include "ClipBuilder.h"
#include <functional>
#include <memory>

// A timeline as a clip of another timeline ("timeline" clips). The inner
// timeline is a GESTimeline of its own per picture and per sound, built from
// the clip's nestedClips with the same steps as the outer one (ClipBuilder)
// and played by GES's own "gessrc" element inside the outer pipeline.
//
// An inner timeline is never edited while it lives: a change inside replaces
// the nested clip.
namespace NestedSource {

// The inner timelines of one preview, which composite at the preview's reduced
// size too (GESTrack:preview-divisor, GL mode). setDivisor(): main thread, while
// nothing streams, as for the outer timeline.
struct PreviewState;
using Preview = std::shared_ptr<PreviewState>;
Preview newPreview();
void setDivisor(const Preview &preview, int divisor);

// What the builder of the outer timeline knows and the inner one needs too.
struct Context {
    int width = 0, height = 0, fpsNum = 0, fpsDen = 1;
    bool gl = false;
    QString projectDir;
    Preview preview;        // null: a render, always full size
    // The asset for a file, or null when there is none (the clip is left out).
    // Borrowed; must not run the event loop (GES_GL_MODE is pinned meanwhile).
    std::function<GESAsset *(const QString &path)> asset;
    // Sound mixed as float: nothing is cut off at full scale (measuring).
    bool floatAudio = false;
};

// Places a "timeline" clip. Everything inner is built before it returns; null
// when the layer refuses it or there is nothing in it. As everything in
// ClipBuilder: main thread, GL mode in force.
GESClip *addClip(GESLayer *layer, const ClipBuilder::Clip &clip, GESTrackType type, const Context &ctx);

// The sound of a clip list alone as a timeline of its own, built as the sound of
// a "timeline" clip (analyze_audio). No video track, so nothing of a picture is
// decoded. As long as the clips, silent at the end where the sound is shorter.
// Floating reference; main thread, GL mode off.
GESTimeline *audioTimeline(const QVariantList &clips, const Context &ctx);

// Files used by the clip list, those inside "timeline" clips included; once
// each, in order of appearance.
QStringList mediaPaths(const QVariantList &clips);

// Tests: inner timelines alive, those of previews and renders together.
int aliveCount();
// Tests: width in pixels at which each inner video track composites.
QList<int> outputWidths(const Preview &preview);

} // namespace NestedSource

#endif // NESTEDSOURCE_H
