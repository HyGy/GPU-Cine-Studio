#ifndef TRANSCRIPTTOOLS_H
#define TRANSCRIPTTOOLS_H

#include "ToolCall.h"

#include <QObject>
#include <QPointer>

class EditCommands;
class ToolRegistry;

// What is said in the clips, and the subtitle tracks: transcribe,
// get_transcript, search_transcripts, get_subtitles, create_subtitles,
// edit_subtitles, delete_subtitle_track. The work is done where the user's
// own clicks do it (TranscriptCommands.qml, SubtitleStore.qml).
class TranscriptTools : public QObject
{
    Q_OBJECT
public:
    explicit TranscriptTools(EditCommands *edit, QObject *parent = nullptr);
    void registerTools(ToolRegistry *registry);

private:
    using Done = std::function<void(const QJsonObject &)>;
    void wait(const QJsonObject &query, qint64 until, const CallContext &ctx, Done done);

    QPointer<EditCommands> m_edit;
};

#endif // TRANSCRIPTTOOLS_H
