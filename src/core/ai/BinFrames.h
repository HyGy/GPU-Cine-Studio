#ifndef BINFRAMES_H
#define BINFRAMES_H

#include "ToolCall.h"

#include <QObject>
#include <QPointer>
#include <QThreadPool>
#include <atomic>
#include <functional>

class BackendManager;
class TimelineQueries;
class ToolRegistry;
class QQmlEngine;

// The get_bin_frames tool: pictures of files in the Project Bin without using
// a monitor or the timeline. Files are opened by a decoder of their own
// (MediaFrames.h) in one background thread, one call after the other, with the
// "Thumbnail decoding device" of the app (CPU mode: software).
class BinFrames : public QObject
{
    Q_OBJECT
public:
    BinFrames(TimelineQueries *queries, QQmlEngine *engine, QObject *parent = nullptr);
    ~BinFrames() override;

    void registerTools(ToolRegistry *registry);

private:
    using Done = std::function<void(const QJsonObject &)>;
    void frames(const QJsonObject &args, const CallContext &ctx, Done done);
    BackendManager *backend() const;

    TimelineQueries *m_queries;
    QPointer<QQmlEngine> m_engine;
    QThreadPool m_pool;
    std::atomic<bool> m_quit{false};
};

#endif // BINFRAMES_H
