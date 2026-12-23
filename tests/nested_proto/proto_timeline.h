// PROTOTYPE: builds a GES timeline from a .gpucs-like project the way
// RenderEngine / TimelineEngine do, with clips of clipKind "timeline"
// (timelineRef) either flattened into the outer one or really nested.
#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <ges/ges.h>

namespace Proto {
struct Project {
    QJsonObject root;
    QMap<QString, QJsonObject> timelines;
    int w = 640, h = 360, fpsN = 25, fpsD = 1;
    bool gl = true;
    bool nested = true;         // false: flatten
    bool transparent = true;    // the inner canvas is transparent where it is empty
};
bool load(const QString &path, Project &p);
// Pure data: the timeline's clips with every nested timeline replaced by its
// clips. `rows` = the resulting tracks, top video first. Counts what cannot
// be expressed (cut transitions / fades, effects of the nested clip).
struct Flat { QJsonArray clips; QStringList rows; QStringList lost; };
Flat flatten(const Project &p, const QString &timelineId);
GESTimeline *build(Project &p, const QString &timelineId, int types = GES_TRACK_TYPE_VIDEO | GES_TRACK_TYPE_AUDIO,
                   bool inner = false);
GESClip *nestedClip(Project &p, const QString &ref, int types);
bool hasCycle(const Project &p, const QString &from, QStringList path = {});
}
