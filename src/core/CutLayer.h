#ifndef CUTLAYER_H
#define CUTLAYER_H

#include "ClipBuilder.h"
#include "TrackBetween.h"

// The GES side of a Track Between node (TrackBetween.h).
namespace CutLayer {

// Places a "cut" record; null when the layer refuses it.
GESClip *addClip(GESLayer *layer, const ClipBuilder::Clip &clip);

// After the effects of a clip: when its grade has the node, the cut-out goes to
// the record's clip from here on.
void addTap(GESClip *gesClip, const ClipBuilder::Clip &clip);

} // namespace CutLayer

#endif // CUTLAYER_H
