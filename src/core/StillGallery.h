#ifndef STILLGALLERY_H
#define STILLGALLERY_H

#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QQuickImageProvider>
#include <QRectF>
#include <QStringList>
#include <QVariantList>
#include <functional>
#include <memory>

class TimelineEngine;

// The project's Gallery (Colour tab): stills = the program monitor's picture
// at one moment + the grade the clip had then. Pictures are PNG files in
// <project>/stills/<000>/<name>.png (user data, so not in .cache), the list is
// the project file's additive `gallery` object:
//   {nextId, stills: [{id, name, file, clipName, timeline, timecode, width,
//    height, created, grade|null}]}
// Taking, renaming and deleting a still are not undo steps. A deleted still's
// file goes away only after the project was saved without it.
//
// Compare: one still is shown beside the current picture, split at `split`
// (0..1); vertical = the line stands upright, the still is on the left / top.
// Display only: never part of a render.
//
// QML singleton "Stills"; pictures as image://still/<id> (sourceSize scales).
class StillGallery : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList stills READ stills NOTIFY changed)
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(TimelineEngine *engine READ engine WRITE setEngine NOTIFY engineChanged)
    Q_PROPERTY(QString compareId READ compareId WRITE setCompareId NOTIFY compareChanged)
    Q_PROPERTY(double split READ split WRITE setSplit NOTIFY compareChanged)
    Q_PROPERTY(bool vertical READ vertical WRITE setVertical NOTIFY compareChanged)
public:
    explicit StillGallery(QObject *parent = nullptr);
    ~StillGallery() override;

    QVariantList stills() const;             // without the grade: {..., hasGrade, missing}
    int revision() const { return m_revision; }
    TimelineEngine *engine() const;
    void setEngine(TimelineEngine *e);

    // ---- the project
    Q_INVOKABLE void open(const QString &projectDir, const QVariant &gallery = QVariant());
    // {} without stills (nothing is written into the project then)
    Q_INVOKABLE QVariantMap toJson() const;
    // Save As: the pictures go along. False when one could not be copied.
    Q_INVOKABLE bool copyTo(const QString &newProjectDir);
    // The project file was written: files of deleted stills may go now.
    Q_INVOKABLE void projectSaved();

    // ---- stills
    // The monitor's picture now. info: {name, clipName, timeline, timecode, grade}.
    // {ok, id | message}
    Q_INVOKABLE QVariantMap take(const QVariantMap &info);
    QString add(const QImage &rgba, const QVariantMap &info);   // the id, "" = no picture / no project
    Q_INVOKABLE bool rename(const QString &id, const QString &name);
    Q_INVOKABLE bool remove(const QString &id);
    Q_INVOKABLE QVariant grade(const QString &id) const;        // object or null
    QJsonObject entry(const QString &id) const;
    QStringList ids() const;
    QImage image(const QString &id) const;
    Q_INVOKABLE void waitForFiles() const;                       // pictures still being written

    // ---- compare
    QString compareId() const { return m_compareId; }
    void setCompareId(const QString &id);
    double split() const { return m_split; }
    void setSplit(double s);
    bool vertical() const { return m_vertical; }
    void setVertical(bool v);

    // What the scopes measure while a still is compared: splitPicture() of a
    // frame, callable on any thread. Empty without a comparison.
    std::function<QImage(const QImage &)> overlay() const;

    QQuickImageProvider *createProvider();

    // ---- pure picture work (any thread; unit-tested)
    // The still laid over the left / top part of `frame`, as the monitor shows it.
    static QImage splitPicture(const QImage &frame, const QImage &still, double split, bool vertical);
    // still | current side by side, each at most maxDim on its longer side.
    static QImage sideBySide(const QImage &still, const QImage &current, int maxDim);
    // Levels of a region (fractions 0..1), 0..100 % of full scale:
    // {red|green|blue|luma: {black (1st percentile), mid (median), white (99th), mean}, saturation, warmth}
    static QJsonObject levels(const QImage &rgba, const QRectF &region = QRectF(0, 0, 1, 1));
    // current - still of every number in levels()
    static QJsonObject difference(const QJsonObject &still, const QJsonObject &current);

    struct Store;                            // pictures, shared with the image provider's threads
signals:
    void changed();
    void engineChanged();
    void compareChanged();
    void failed(const QString &message);     // a picture could not be written

private:
    int indexOf(const QString &id) const;
    void touch();

    QList<QJsonObject> m_items;
    int m_nextId = 1;
    int m_revision = 0;
    QString m_dir;
    QStringList m_deleted;                   // files of deleted stills, until the next save
    QPointer<QObject> m_engine;
    QString m_compareId;
    double m_split = 0.5;
    bool m_vertical = true;
    std::shared_ptr<Store> m_store;
};

#endif // STILLGALLERY_H
