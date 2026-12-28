#ifndef PROJECTTOOLS_H
#define PROJECTTOOLS_H

#include "ToolCall.h"

#include <QObject>
#include <QPointer>

class EditCommands;
class StudioTools;
class ToolRegistry;

// The project as a whole: open_project, save_project, new_project, proxies
// (get_proxies, manage_proxies), set_preview_scale, the Clip Monitor (get_clip_monitor,
// set_clip_monitor), export_timelines and import_timelines. Done in QML by
// ProjectCommands.qml. Nothing on the disk is written over (save_project writes
// the open project's own file, like the user's Save), and unsaved work is never
// thrown away.
class ProjectTools : public QObject
{
    Q_OBJECT
public:
    ProjectTools(StudioTools *studio, EditCommands *edit, QObject *parent = nullptr);
    void registerTools(ToolRegistry *registry);

private:
    using Done = std::function<void(const QJsonObject &)>;
    // until the program has finished loading, or asks the user something
    void waitLoaded(QJsonObject result, qint64 since, const CallContext &ctx, Done done);
    void waitMonitor(const QJsonObject &args, qint64 until, const CallContext &ctx, Done done);

    QPointer<StudioTools> m_studio;
    QPointer<EditCommands> m_edit;
};

#endif // PROJECTTOOLS_H
