#ifndef LUTLIBRARY_H
#define LUTLIBRARY_H

#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVariantList>

#include "ml/AutoLutMath.h"

// The project's LUTs (Colour tab > Gallery > LUTs): made by the automatic
// colour (AutoColour.h) or brought in by the user. Files are
// <project>/luts/<000>/<clip>_<method>_<date>-<time>.cube with a small picture
// (.png) of the same name; the list is the project file's additive `luts`
// object: {nextId, luts: [{id, name, file, method, credit, size, created}]}.
//
// Nodes name a LUT by `file`, relative to the project's folder (as every file
// of an effect may be), so the folder can be moved. Adding, renaming and
// deleting are not undo steps. The file of a deleted LUT goes only when the
// project was saved and nothing in the folder's projects names it.
//
// QML singleton "Luts".
class LutLibrary : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList luts READ luts NOTIFY changed)
public:
    explicit LutLibrary(QObject *parent = nullptr) : QObject(parent) {}

    QVariantList luts() const;               // {..., picture (url or ""), missing}

    // ---- the project (as StillGallery)
    Q_INVOKABLE void open(const QString &projectDir, const QVariant &saved = QVariant());
    Q_INVOKABLE QVariantMap toJson() const;
    Q_INVOKABLE bool copyTo(const QString &newProjectDir);
    Q_INVOKABLE void projectSaved();

    // ---- LUTs; the results: {ok, id, name, file | message}
    // `before`: a picture the LUT is for, "" = a colour chart is shown.
    QVariantMap add(const AutoLutMath::Lut3 &lut, const QString &clipName, const QString &method,
                    const QString &credit, const QImage &before);
    Q_INVOKABLE QVariantMap importFile(const QString &path);
    Q_INVOKABLE QVariantMap exportFile(const QString &id, const QString &path) const;
    Q_INVOKABLE bool rename(const QString &id, const QString &name);
    Q_INVOKABLE bool remove(const QString &id);
    // By the file a node names; {} = not from this list.
    Q_INVOKABLE QVariantMap byFile(const QString &file) const;

signals:
    void changed();

private:
    QVariantMap put(const QByteArray &cube, const AutoLutMath::Lut3 &lut, QString name, const QString &fileStem,
                    QJsonObject info, const QImage &before);
    int indexOf(const QString &id) const;

    QList<QJsonObject> m_items;
    int m_nextId = 1;
    QString m_dir;
    QStringList m_deleted;
};

#endif // LUTLIBRARY_H
