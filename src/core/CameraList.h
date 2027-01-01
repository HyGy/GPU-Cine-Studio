#pragma once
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
    static QStringList standardFolders();

private:
    struct Camera { QJsonObject json; QString name, about, search; int width = 0, height = 0; };
    void read();
    QStringList m_folders;
    QList<Camera> m_cameras;
    bool m_read = false;
};
