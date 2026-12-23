#ifndef NESTEDSOURCE_H
#define NESTEDSOURCE_H

#include "ClipBuilder.h"
#include <functional>

// A timeline as a clip of another timeline ("timeline" clips). The inner
// timeline is a GESTimeline of its own per picture and per sound, built from
// the clip's nestedClips with the same steps as the outer one (ClipBuilder)
// and played by GES's own "gessrc" element inside the outer pipeline.
//
// An inner timeline is never edited while it lives: a change inside replaces
// the nested clip.
namespace NestedSource {

// What the builder of the outer timeline knows and the inner one needs too.
struct Context {
    int width = 0, height = 0, fpsNum = 0, fpsDen = 1;
    bool gl = false;
    QString projectDir;
    // The asset for a file, or null when there is none (the clip is left out).
    // Borrowed; must not run the event loop (GES_GL_MODE is pinned meanwhile).
    std::function<GESAsset *(const QString &path)> asset;
};

// Places a "timeline" clip. Everything inner is built before it returns; null
// when the layer refuses it or there is nothing in it. As everything in
// ClipBuilder: main thread, GL mode in force.
GESClip *addClip(GESLayer *layer, const ClipBuilder::Clip &clip, GESTrackType type, const Context &ctx);

// Files used by the clip list, those inside "timeline" clips included; once
// each, in order of appearance.
QStringList mediaPaths(const QVariantList &clips);

// Tests: inner timelines alive, those of previews and renders together.
int aliveCount();

} // namespace NestedSource

#endif // NESTEDSOURCE_H
