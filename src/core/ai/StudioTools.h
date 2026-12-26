#ifndef STUDIOTOOLS_H
#define STUDIOTOOLS_H

#include "ToolCall.h"

#include <QObject>
#include <QPointer>

class ToolRegistry;

// The parts of the program beside the timeline: renders (get_render_settings,
// start_render, get_render_jobs, cancel_render), the project's LUTs (list_luts,
// manage_lut) and the AI models (list_ai_models, manage_ai_model). The work is
// done in QML, where the user's own clicks do it: main.qml studioCommand(),
// StudioCommands.qml. Here only the paths a call names are looked at: nothing
// that is on the disk is ever written over.
class StudioTools : public QObject
{
    Q_OBJECT
public:
    explicit StudioTools(QObject *root, QObject *parent = nullptr);
    void registerTools(ToolRegistry *registry);

private:
    using Done = std::function<void(const QJsonObject &)>;
    QJsonObject run(QJsonObject args, const char *what) const;
    void wait(const QJsonObject &args, qint64 until, const CallContext &ctx, Done done);

    QPointer<QObject> m_root;
};

#endif // STUDIOTOOLS_H
