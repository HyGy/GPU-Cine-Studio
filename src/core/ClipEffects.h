#ifndef CLIPEFFECTS_H
#define CLIPEFFECTS_H

#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVector>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

// Qt "signals" kulcsszó ütközik a GLib-bel (lásd TimelineEngine.h)
#ifdef signals
#undef signals
#endif
#include <ges/ges.h>
#define signals Q_SIGNALS

// Shared GES-application layer for per-clip effects, used by both
// TimelineEngine (live preview) and RenderEngine (export) so the two
// pipelines can never silently diverge on what an effect actually does.
namespace ClipEffects {

// effectsJson: JSON array string, e.g.
//   [{"id":"e1","type":"lut3d","enabled":true,"params":{"lut-file":"luts/x.cube","intensity":1.0}}]
// Applied in array order (top-effect index == array index). Disabled
// entries are either skipped entirely (DisabledEffects::Skip - export, and
// transform/fade which have no "active" property) or built into the clip
// with the GES "active" property FALSE (DisabledEffects::AddInactive - the
// live preview), so that enabling/disabling later is just a property flip
// on the live GES objects (see planLiveUpdate()/applyLive() below) instead of
// a full timeline rebuild.
// glMode: the clip's timeline runs in GL timeline mode (GlTimeline.h), i.e.
// the effect chain receives/returns GLMemory - effects with a GPU
// implementation drop their glupload/gldownload bracket, CPU-only ones get
// a gldownload/glupload bracket instead.
// ---- Colour grade (Colour tab) ----
// A clip's effects array may hold at most ONE grade entry:
//   {"id":"grade","type":"grade","enabled":true,
//    "nodes":[{"id":"n1","type":"corrector","enabled":true,"label":"",
//              "params":{...},"x":0,"y":0}, ...],
//    "links":[{"from":"src","to":"n1","port":0}, ..., {"from":"n1","to":"out","port":0}]}
// Node types: corrector | lut3d (one input) | parallel | layer (mixers, any
// number of input ports; layer params mode + opacity) | splitter | combiner |
// media | between (the last one: TrackBetween.h). "links" is optional:
// without it the nodes run in array order (the Colour tab's first, serial
// format). Semantics (src/out pseudo nodes, passthrough rules, blend modes):
// src/core/gl/gstgradegraphcommon.h.
// Wherever it sits in the array it runs LAST, after the list (Resolve's
// order: the Edit-page effects first, then the colour grade).
// Only the Colour tab writes the grade; every other effect writer keeps it
// untouched and addresses the list WITHOUT it (listEffects()/withGrade()).
constexpr const char *kGradeType = "grade";
// The grade's single effect (flatten()): type and its one param.
constexpr const char *kGradeGraphType = "gradegraph";
constexpr const char *kFxGraphType = "fxgraph";       // an effect of the list, as a graph of one node
constexpr const char *kGradeGraphParam = "graph";
bool isGradeEntry(const QJsonValue &v);
// The array without its grade entry (the "list" the Effect Stack shows).
QJsonArray listEffects(const QJsonArray &effects);
// The grade entry, or an empty object.
QJsonObject gradeOf(const QJsonArray &effects);
// `list` (any grade in it dropped) + `grade` appended (none if empty).
QJsonArray withGrade(const QJsonArray &list, const QJsonObject &grade);
// The grade's "graph" param: {"nodes":[{id,type,enabled,params}...],
// "links":[{from,to,port}...]} as compact JSON (label/x/y dropped, "links"
// only when the grade has it). LUT paths stay as stored (relative ones are
// resolved when the value reaches the element, resolveGraphPaths()).
// A corrector with params.lut / params.lutIntensity expands here, in the
// generated graph only, into corrector -> lut3d (id "<id>~lut", the
// corrector's outgoing links moved behind it); the stored grade is unchanged.
QString gradeGraphJson(const QJsonObject &grade);
// blur, mosaic, ...: effects both the list and a corrector (params.fx) can have (gstgradefxcommon.h)
bool isNodeEffect(const QString &type);
// Crop, Flip, Rotate: in the effect list they run last, after the grade, so that its windows, masks and
// tracks stay where they are in the recording; on a node they run where the node is.
bool isShapeEffect(const QString &type);
// The graph JSON with every lut3d node's "lut-file" resolved against the
// project dir (unparsable JSON comes back unchanged).
QString resolveGraphPaths(const QString &graphJson, const QString &projectDir);
// The grade of a whole timeline (Colour tab, Timeline mode). On the timeline
// itself it is one element behind the finished picture (makeTimelineGrade());
// a clip that IS a timeline gets it as a "timelinegrade" entry in front of its
// own effects (NestedTimelines.js withInnerGrade(), only in the list for the
// engine, never stored).
constexpr const char *kTimelineGradeId = "@timeline";
constexpr const char *kTimelineGradeType = "timelinegrade";
// The element for it ("" / no nodes / switched off = hands the picture
// through), floating; nullptr when it is missing. The canvas is RGBA.
GstElement *makeTimelineGrade(const QString &gradeJson, const QString &projectDir, bool glMode);
// The "graph" of that element for a stored grade ("" = none).
QString timelineGraph(const QString &gradeJson, const QString &projectDir);
// What applyToClip()/planLiveUpdate() work on: the list entries in order,
// then the grade as ONE entry
//   {id: <gradeId>, type: "gradegraph", enabled: grade.enabled,
//    params: {graph: gradeGraphJson(grade)}}
// (none for a grade without nodes). An array without a grade comes back
// unchanged.
QJsonArray flatten(const QJsonArray &effects);
// The clip's built grade element (gccgradegraph / gcsgradegraph; borrowed,
// owned by the clip's effect bin) or nullptr.
GstElement *gradeGraphElement(GESClip *clip);
// Live "node-thumbs" switch of the clip's grade element (no rebuild).
// False when the clip has no built grade.
bool setGradeNodeThumbs(GESClip *clip, bool on, int width = 128);
// The grade element's node input probe ("probe-node" / "probe-width",
// gstgradegraphcommon.h): node "" = off. False when the clip has no grade.
void setGradeTimeOffset(GESClip *clip);
bool setGradeProbe(GESClip *clip, const QString &nodeId, int width);

enum class DisabledEffects { Skip, AddInactive };
void applyToClip(GESClip *clip, const QString &effectsJson, const QString &projectDir, bool glMode = false,
                 DisabledEffects disabled = DisabledEffects::Skip);

// Live-updates a single parameter on an already-applied effect (found by
// its "id" via GESMetaContainer metadata - see applyToClip()). Returns
// false if the effect isn't found on this clip or the property doesn't
// exist on the underlying GStreamer element.
bool setParam(GESClip *clip, const QString &effectId, const QString &param,
              const QVariant &value, const QString &projectDir);

// Sets one named GES child property from a QVariant, picking the GValue
// type from the property's own GParamSpec (double/float/int/uint/bool/
// string/enum). Shared with TitleClips so title params and effect params
// can never diverge on type handling. Returns false if the element has no
// such child property or its type isn't supported.
bool setChildProperty(GESTimelineElement *element, const QString &propName, const QVariant &value);

// Resolves a possibly-relative asset path (LUT file, overlay image) stored
// in effects JSON against the project directory. Absolute paths and
// file:// URIs pass through (prefix stripped for the latter).
QString resolveAssetPath(const QString &projectDir, const QString &path);

// ---- In-place (live) updates ----
// An edit of a clip's effects JSON that can be applied by changing properties
// on the LIVE GES objects instead of rebuilding the timeline.
//   SetEnabled   - the GES "active" flag of a top effect (needs a commit).
//   SetParam     - a static number/bool parameter of a top effect: any
//                  keyframe binding on it is removed, then the child
//                  property is set (what the inspector slider already does
//                  live during a drag).
//   SetKeyframes - a keyframed parameter ({"kf":[{t,v},...]}, clip media
//                  time) of a top effect: the existing control source's
//                  points are replaced in place, or a new binding is
//                  attached exactly as applyToClip() does (applyAnimation()).
//   ApplySourceEntry - a "transform" (Position and Zoom) or "fade" entry
//                  changed (params or enabled): it has no top effect, it is
//                  re-applied as a whole on the clip's video source
//                  positioner (fposx/fposy/fwidth/fheight, keyframes
//                  included; "alpha" ramp), leaving exactly the state a
//                  rebuild would build. A disabled transform gets GES's own
//                  fresh-clip auto fit, a disabled fade alpha 1.0.
// SetParam also covers the curves effect's "curve-points" string.
// File-path params, other strings, a removed param, add/remove/reorder, a
// second transform/fade entry or any other change still need the full rebuild.
struct LiveOp {
    enum Kind { SetEnabled, SetParam, SetKeyframes, ApplySourceEntry } kind = SetEnabled;
    QString effectId;
    QString type;
    bool enabled = true;     // SetEnabled, ApplySourceEntry
    QString param;
    QVariant value;          // SetParam: the number/bool/string
    QString keyframesJson;   // SetKeyframes: the param's JSON value {"kf":[...]}
    QString paramsJson;      // ApplySourceEntry: the entry's whole params object
};
// Compares old/new effects JSON; returns true and fills `ops` only if the
// whole difference is expressible as LiveOps. False => caller must rebuild.
bool planLiveUpdate(const QString &oldJson, const QString &newJson, QVector<LiveOp> &ops);
// Resolves every target on the clip; mutates nothing.
bool canApplyLive(GESClip *clip, const QVector<LiveOp> &ops);
// Applies the ops. needsCommit: a GES "active" flag changed (the caller must
// ges_timeline_commit()). needsRefresh: a property changed that a paused
// preview will not show until a frame is pushed. Returns false on failure.
bool applyLive(GESClip *clip, const QVector<LiveOp> &ops, const QString &projectDir,
               bool &needsCommit, bool &needsRefresh);
// Test read-back: [{id, type, path (gpu|cpu-wrapped|cpu), active, nleActive,
// gldownloadCount}] per top effect.
QVariantList effectsDebug(GESClip *clip);
// Test read-back of one top-effect parameter as the pipeline sees it (a
// transform param or "alpha" without such a top effect: the clip's own video
// source positioner):
// {found, animated, value (the child property now), values: [control
// binding value at each timeline time in `timelineSec`, null when the
// binding has no value there], points: [{t (control-source seconds), v}]}.
QVariantMap paramDebug(GESClip *clip, const QString &effectId, const QString &param,
                       const QVariantList &timelineSec);

}

#endif // CLIPEFFECTS_H
