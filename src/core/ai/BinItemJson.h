#ifndef BINITEMJSON_H
#define BINITEMJSON_H

#include "TimeFmt.h"
#include "core/FrameRate.h"
#include "core/ProjectBinModel.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QModelIndex>
#include <QString>
#include <QStringList>
#include <QUrl>

// The ONE JSON shape of a Project Bin item in MCP results: list_bin_items,
// get_bin_item, import_media (items) all go through itemJson(), so the
// fields (width, height, fps, codec, hasVideo, hasAudio, duration_s, ...)
// never differ between tools.
namespace McpBin {

inline QString localPath(const QString &p)
{
    if (p.startsWith(QLatin1String("file:"))) return QUrl(p).toLocalFile();
    return p;
}

inline QJsonValue strOrNull(const QString &s)
{
    return s.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s);
}

// The id of the enclosing bin item, null at top level (the "Filesystem" /
// "Virtual" pseudo groups are not items: their children are top level).
inline QJsonValue parentIdOf(ProjectBinModel *bin, const QModelIndex &ix)
{
    const QModelIndex parent = ix.parent();
    const bool parentIsItem = parent.isValid() && !bin->data(parent, ProjectBinModel::PseudoRole).toBool();
    return parentIsItem ? QJsonValue(bin->data(parent, ProjectBinModel::IdRole).toString())
                        : QJsonValue(QJsonValue::Null);
}

// itemId, name, kind (folder | title | file), mediaType, path, parentId,
// hasVideo, hasAudio, missing, duration_s (6 decimals), width, height, fps,
// codec. null where unknown. Callers add their own extras (usedByClips,
// metadataReady).
inline QJsonObject itemJson(ProjectBinModel *bin, const QModelIndex &ix, const QJsonValue &parentId)
{
    auto role = [&](int r) { return bin->data(ix, r); };
    const QString id = role(ProjectBinModel::IdRole).toString();
    const bool folder = role(ProjectBinModel::IsFolderRole).toBool();
    const QString type = role(ProjectBinModel::TypeRole).toString();
    const QString kind = folder ? QStringLiteral("folder")
                                : (type == QLatin1String("title") ? QStringLiteral("title") : QStringLiteral("file"));
    QString mediaType = folder ? QStringLiteral("folder") : type;
    if (!folder && type != QLatin1String("title") && type != QLatin1String("video") && type != QLatin1String("audio")
        && type != QLatin1String("image"))
        mediaType = QStringLiteral("other");

    QJsonObject o{
        {QStringLiteral("itemId"), id},
        {QStringLiteral("name"), role(ProjectBinModel::NameRole).toString()},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("mediaType"), mediaType},
        {QStringLiteral("path"), kind == QLatin1String("file") ? strOrNull(localPath(role(ProjectBinModel::PathRole).toString()))
                                                               : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("parentId"), parentId},
        {QStringLiteral("hasVideo"), !folder && role(ProjectBinModel::VideoRole).toBool()},
        {QStringLiteral("hasAudio"), !folder && role(ProjectBinModel::AudioRole).toBool()},
        {QStringLiteral("missing"), role(ProjectBinModel::MissingRole).toBool()},
    };
    QJsonValue dur = QJsonValue::Null, w = QJsonValue::Null, h = QJsonValue::Null, fps = QJsonValue::Null,
               codec = QJsonValue::Null;
    if (!folder) {
        const double ds = TimeFmt::parseDuration(role(ProjectBinModel::DurationRole).toString());
        if (ds >= 0) dur = TimeFmt::round6(ds);
        const QStringList wh = role(ProjectBinModel::ResolutionRole).toString().split(QLatin1Char('x'));
        bool ok1 = false, ok2 = false;
        if (wh.size() == 2) {
            const int wi = wh[0].trimmed().toInt(&ok1), hi = wh[1].trimmed().toInt(&ok2);
            if (ok1 && ok2 && wi > 0 && hi > 0) { w = wi; h = hi; }
        }
        int n = 0, d = 0;
        if (FrameRate::parse(role(ProjectBinModel::FrameRateRole).toString(), n, d)) fps = double(n) / double(d);
        QString c = role(ProjectBinModel::VideoCodecRole).toString();
        if (c.isEmpty()) c = role(ProjectBinModel::AudioCodecRole).toString();
        if (!c.isEmpty()) codec = c;
    }
    o.insert(QStringLiteral("duration_s"), dur);
    o.insert(QStringLiteral("width"), w);
    o.insert(QStringLiteral("height"), h);
    o.insert(QStringLiteral("fps"), fps);
    o.insert(QStringLiteral("codec"), codec);
    return o;
}

// clipId lists per bin item (sourceItemId; clips without one by path).
inline QHash<QString, QStringList> clipsByItem(ProjectBinModel *bin, const QJsonArray &clips)
{
    QHash<QString, QStringList> out;
    for (const QJsonValue &v : clips) {
        const QJsonObject c = v.toObject();
        QString item = c.value(QStringLiteral("sourceItemId")).toString();
        const QString path = c.value(QStringLiteral("itemPath")).toString();
        if (item.isEmpty() && !path.isEmpty()) item = bin->itemIdForPath(path);
        if (!item.isEmpty()) out[item].append(c.value(QStringLiteral("clipId")).toString());
    }
    return out;
}

} // namespace McpBin

#endif // BINITEMJSON_H
