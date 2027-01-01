#pragma once
#include <QList>
#include <QString>

// Words with their times -> the lines of a transcript, and .srt / .vtt files.
// Qt Core only; unit test: tests/unit/tst_speechlines.cpp.
struct SpeechWord { QString text; double start = 0, end = 0; bool join = false; };     // seconds; join: no space before it
struct SpeechLine { double start = 0, end = 0; QString text; bool edited = false; };

namespace SpeechLines {
// A new line after a sentence, a pause, and before it gets too long for a
// subtitle (then at the best place: after a comma, else at the longest pause).
QList<SpeechLine> make(const QList<SpeechWord> &words);

// {} + *error when there is not a single line in it. Overlapping lines (the
// automatic captions of YouTube) end where the next one starts.
QList<SpeechLine> parse(const QByteArray &file, QString *error, bool keepRows = false);   // keepRows: a subtitle's line breaks stay
QByteArray toSrt(const QList<SpeechLine> &lines);
}
