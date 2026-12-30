#ifndef STUDIOTOOLS_H
#define STUDIOTOOLS_H

#include "ToolCall.h"

#include <QObject>
#include <QPointer>

class EditCommands;
class ToolRegistry;

// The parts of the program beside the timeline: renders (get_render_settings,
// start_render, get_render_jobs, cancel_render), the project's LUTs (list_luts,
// manage_lut), the AI models (list_ai_models, manage_ai_model) and what one of
// them does to a clip (auto_colour, track_window, set_object_mask, follow_object) and the objects of the recordings (list_objects,
// add_object_point, track_object, change_object). The work is
// done in QML, where the user's own clicks do it: main.qml studioCommand(),
// StudioCommands.qml. Here only the paths a call names are looked at: nothing
// that is on the disk is ever written over.
class StudioTools : public QObject
{
    Q_OBJECT
public:
    explicit StudioTools(QObject *root, EditCommands *edit, QObject *parent = nullptr);
    void registerTools(ToolRegistry *registry);
    // studioCommand({do: what, ...args}); ok is set
    QJsonObject run(QJsonObject args, const char *what) const;

private:
    using Done = std::function<void(const QJsonObject &)>;
    void wait(const QJsonObject &args, qint64 until, const CallContext &ctx, Done done);

    // polls `what` until it is not `working` any more; its edit is one undo step of the client.
    // until (ms since the epoch, 0 = none): the client gets its answer then, the work goes on
    void waitResult(const char *what, const char *stop, const CallContext &ctx, Done done, qint64 until = 0);

    QPointer<QObject> m_root;
    QPointer<EditCommands> m_edit;
};

#endif // STUDIOTOOLS_H
