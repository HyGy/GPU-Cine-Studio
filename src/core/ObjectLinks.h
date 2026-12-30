#pragma once
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QSizeF>
#include <QVariantMap>
#include <QVector>

// What the timelines use of the recordings' objects (Logging, Objects tab; ObjectStore.qml). A clip
// only names the object, here the name is replaced by what it stands for, just before a clip list
// goes to an engine: the same way for the preview, a render and the timelines inside.
//
//  - a node: params.objectMask = {object, grow, soft, invert, fine} gets the `layers` of the object.
//    An object that is not there, or has no mask yet, gives an empty list: the node does nothing.
//  - a title: its Position and Zoom has follow = {object, at, size, even}. Its params are where the
//    title stands on the picture `at` (media time of the recording); from there it moves as the
//    object does on the clips under the title. They are replaced by the keyframes of that.
//
// A timeline of a linked project comes with its own objects written in (NestedTimelines.js):
// `layers`, or follow.track = {media, layers}, with absolute paths.
//
// QML singleton "ObjectLinks". Main thread.
class ObjectLinks : public QObject
{
    Q_OBJECT
public:
    explicit ObjectLinks(QObject *parent = nullptr);
    ~ObjectLinks() override;

    // the project's objects, as in its file: at every change
    Q_INVOKABLE void setObjects(const QVariantList &objects);

    // The clip list with everything filled in, the layers of Track Between nodes too (TrackBetween.h), at every depth. w, h: the canvas; projectDir: where masks/ is.
    static QVariantList resolved(const QVariantList &clips, double w, double h, const QString &projectDir);
    // The Clean Voice effects of a clip go through here on the way: CleanVoice::resolved(effects, recording, projectDir).
    static QString (*voice)(const QString &, const QString &, const QString &);
    static QJsonObject resolvedGrade(const QJsonObject &grade);

    // Position and Zoom of a title that follows: {params: {fposx: {kf: [...]}, ...}}, or {why}.
    // title, clips: maps of a clip list. follow: as in the effect. at < 0: the picture at `now` (timeline, s); `at` is answered too.
    Q_INVOKABLE QVariantMap follow(const QVariantMap &title, const QVariantList &clips, const QVariantMap &follow, const QVariantMap &params,
                                   double now, double w, double h, const QString &projectDir) const;

    // Where Flip and Rotate put the picture of a node (PictureTurn.h), at each media time of `times`:
    // [{before, after}]. before: a point of the node's input -> of the recording; after: -> of the clip's
    // finished picture. Each [a, b, c, d]: x = a x + b y, y = c x + d y, from the middle, in fractions of w and h.
    Q_INVOKABLE QVariantList turns(const QVariantList &effects, const QVariantMap &grade, const QString &node, const QVariantList &times, double w, double h) const;

    // ---- the arithmetic
    struct Seen { double t = 0, x = 0, y = 0, size = 0; };              // media time; 0..1 in the picture; size 0: not seen
    // `key` of the samples made even: at each a straight line laid through its neighbours, the near
    // ones (about sigma seconds) counting most. A steady movement stays as it is, at both ends too.
    static QVector<double> even(const QVector<double> &t, const QVector<double> &v, double sigma);
    struct Key { double t, v; };
    // those that a straight line between their neighbours gives within `off` are left out
    static QVector<Key> thin(const QVector<Key> &keys, double off);
    // Where the object is, of all its files (a later one counts), from..to; frames without it are left out. The files are read once.
    static QVector<Seen> motion(const QStringList &paths, double from, double to, QSizeF *picture = nullptr);

private:
    QHash<QString, QJsonObject> m_objects;
};
