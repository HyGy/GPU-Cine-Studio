#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QVariantList>

// Lenses of known cameras (field of view, distortion, read-out time), for stabilising. Every *.json of
// two folders: the one that comes with the program (data/cameras, scripts/make-camera-list.py) and the
// user's own, <data folder>/cameras. Each is {format: 1, cameras: [{id, brand, camera, lens, mode, width,
// height, fps, fov (degrees across), readout (ms | null), matrix [fx, fy, cx, cy], distortion [4], ...}]}.
// Read when it is first asked for.
class CameraList : public QObject
{
    Q_OBJECT
public:
    explicit CameraList(QObject *parent = nullptr, const QStringList &folders = {});
    // Those whose picture has the shape of width x height (0 = any) and that have every word of `text`:
    // [{id, name, about}], the same size first.
    Q_INVOKABLE QVariantList find(const QString &text, int width, int height);
    Q_INVOKABLE QVariantMap camera(const QString &id);      // the whole entry + name, about; {} = not there
    // Which camera made this recording: what the file itself says ("DJI Osmo Action"), "" = nothing or not
    // read yet (then read away from the window's thread, and modelRead() follows).
    Q_INVOKABLE QString modelOf(const QString &path);
    // The entry for that camera: same picture size and rate, and of several the one that sees neither the most
    // nor the least. {} = none of the list, or nothing of this picture's shape.
    Q_INVOKABLE QVariantMap match(const QString &model, int width, int height, double fps);
    static QString readModel(const QString &path);          // MP4 / MOV
    static QStringList standardFolders();

signals:
    void modelRead(const QString &path);

private:
    struct Camera { QJsonObject json; QString name, about, search, model; int width = 0, height = 0; };
    void read();
    QStringList m_folders;
    QList<Camera> m_cameras;
    bool m_read = false;
    QHash<QString, QString> m_models;       // path -> model; being read: null
};
