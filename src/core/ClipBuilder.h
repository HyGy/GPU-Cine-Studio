#ifndef CLIPBUILDER_H
#define CLIPBUILDER_H

#include "TimeConv.h"
#include "TimelineClip.h"
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariantMap>

// Qt "signals" collides with GLib (see ClipEffects.h)
#ifdef signals
#undef signals
#endif
#include <ges/ges.h>
#define signals Q_SIGNALS

// The steps that turn a project clip into a GES clip, shared by the live
// preview (TimelineEngine) and the export (RenderJob), so that both build the
// same graph. What differs on purpose stays with the caller: where the asset
// comes from (preview: AssetLoader's result, proxy included; export: always the
// original file), the preview's bookkeeping, meters and live track controls.
//
// Everything here must run with the timeline's GL mode in force (see
// GlTimeline::GesGlModeGuard), on the main thread.
namespace ClipBuilder {

using Clip = TimelineClip;

Clip fromMap(const QVariantMap &m);
QList<Clip> fromList(const QVariantList &clips);

// "file:///x" and "/x" both give "/x".
QString localPath(const QString &itemPath);

// V tracks from the highest number down (on top), then A tracks upwards: the
// layer order of a timeline. Ids of other kinds are left out. "V2^1" (TrackBetween.h)
// comes right above V2.
QStringList orderedTrackIds(const QStringList &trackIds);

// The video track's restriction caps: an RGBA canvas (GLMemory in GL mode).
// Transfer full.
GstCaps *canvasCaps(int width, int height, int fpsNum, int fpsDen, bool gl);

// The process-wide title asset (requested once, never released); null + *error
// when GES has none.
GESAsset *titleAsset(QString *error);
// Places a title clip and sets its parameters; null when the layer refuses it.
// The effects of a title that act: Position and Zoom, Fade. The others would work on its whole picture, which
// is mostly see-through, and make that opaque (measured): it would hide what is under it.
QString titleEffects(const QString &effectsJson);
GESClip *addTitle(GESLayer *layer, GESAsset *asset, const Clip &clip);

// False when the clip has neither picture nor sound.
bool trackTypeOf(const Clip &clip, GESTrackType *type);
// A clip's playing speed as the project file has it: 1 = as recorded.
constexpr double kMinSpeed = 0.1, kMaxSpeed = 10.0;
double speedOf(const QVariantMap &clip);

// The clip as it goes into a layer first: a slowed clip is longer than its media
// allows until its speed is set.
TimeConv::Span placedSpan(const Clip &clip);
// Sets the speed of a clip just placed with placedSpan() and gives it its length.
// The speed runs after the clip's effects, which therefore see the media frame by
// frame, in the media's own time (their keyframes need no conversion); track volume,
// pan and meters come after it. Sound keeps its pitch.
bool applySpeed(GESClip *gesClip, const Clip &clip);
// Of a clip in a timeline: its speed, and the index at which an effect of the
// user goes in (ges_clip_add_top_effect(); before the speed).
double speedOf(GESClip *gesClip);
int userEffectIndex(GESClip *gesClip);
// One more effect of our own was put at index 0: the user's stay before it.
void ownEffectAdded(GESClip *gesClip);

// Places a file-backed clip, with its speed; null when the layer refuses it.
GESClip *addMedia(GESLayer *layer, GESAsset *asset, const Clip &clip, GESTrackType type);

// The track's volume and pan, fixed on the clip (the preview sets them live on
// its own tracks instead). After the clip's effects.
void applyTrackAudio(GESClip *gesClip, const Clip &clip);

// Wipe shape, softness and direction of the auto-transitions GES made for the
// overlapping clips. After all clips are in.
void applyTransitions(const QMap<QString, GESLayer *> &layers, const QList<Clip> &clips);

} // namespace ClipBuilder

#endif // CLIPBUILDER_H
