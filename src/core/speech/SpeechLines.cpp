#include "SpeechLines.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>

namespace {
constexpr double kPause = 0.7;      // seconds
constexpr double kLongest = 7;
constexpr int kChars = 84;          // two lines of a subtitle

bool endsSentence(const QString &w)
{
    static const QRegularExpression re(QStringLiteral("[.!?\u2026\u3002\uFF01\uFF1F][\"'\u201D\u2019\u00BB)]*\\z"));
    return re.match(w).hasMatch();
}

SpeechLine lineOf(const QList<SpeechWord> &w, int from, int to)     // [from, to)
{
    SpeechLine l{w[from].start, w[to - 1].end, {}, false};
    for (int i = from; i < to; ++i) l.text += (i > from && !w[i].join ? QStringLiteral(" ") : QString()) + w[i].text;
    return l;
}

// [from, to) in pieces that are not too long
void cut(const QList<SpeechWord> &w, int from, int to, QList<SpeechLine> *out)
{
    const SpeechLine all = lineOf(w, from, to);
    if (to - from < 2 || (all.end - all.start <= kLongest && all.text.size() <= kChars)) { *out << all; return; }
    // the best place, away from the ends
    int best = from + 1;
    double bestScore = -1;
    const double middle = (all.start + all.end) / 2, half = std::max(0.1, (all.end - all.start) / 2);
    for (int i = from + 1; i < to; ++i) {
        const double pause = std::max(0.0, w[i].start - w[i - 1].end);
        const double score = 1 - std::abs(w[i].start - middle) / half + pause * 2
                             + (w[i - 1].text.endsWith(QLatin1Char(',')) ? 0.6 : 0);
        if (score > bestScore) { bestScore = score; best = i; }
    }
    cut(w, from, best, out);
    cut(w, best, to, out);
}

double seconds(const QRegularExpressionMatch &m, int at)
{
    return m.captured(at).toInt() * 3600 + m.captured(at + 1).toInt() * 60 + m.captured(at + 2).toInt()
           + m.captured(at + 3).leftJustified(3, QLatin1Char('0')).toInt() / 1000.0;
}

QString stamp(double s)
{
    const qint64 ms = qRound64(std::max(0.0, s) * 1000);
    return QStringLiteral("%1:%2:%3,%4").arg(ms / 3600000, 2, 10, QLatin1Char('0')).arg(ms / 60000 % 60, 2, 10, QLatin1Char('0'))
        .arg(ms / 1000 % 60, 2, 10, QLatin1Char('0')).arg(ms % 1000, 3, 10, QLatin1Char('0'));
}
}

QList<SpeechLine> SpeechLines::make(const QList<SpeechWord> &words)
{
    QList<SpeechLine> out;
    int from = 0;
    for (int i = 0; i < words.size(); ++i) {
        const bool last = i + 1 == words.size();
        if (!last) {
            const double pause = words[i + 1].start - words[i].end;
            // (a very short sentence - "Yes." - stays with the next one unless there is a pause)
            const bool sentence = endsSentence(words[i].text) && (pause > 0.3 || words[i].end - words[from].start > 1.2);
            if (pause < kPause && !sentence) continue;
        }
        cut(words, from, i + 1, &out);
        from = i + 1;
    }
    return out;
}

QList<SpeechLine> SpeechLines::parse(const QByteArray &file, QString *error, bool keepRows)
{
    static const QRegularExpression times(QStringLiteral(
        "^\\s*(?:(\\d+):)?(\\d{1,2}):(\\d{2})[,.](\\d{1,3})\\s*-->\\s*(?:(\\d+):)?(\\d{1,2}):(\\d{2})[,.](\\d{1,3})"));
    static const QRegularExpression tags(QStringLiteral("<[^>]*>|\\{\\\\[^}]*\\}")), number(QStringLiteral("^\\d+$"));
    QString all = QString::fromUtf8(file);
    // (old files of other programs)
    if (all.contains(QChar::ReplacementCharacter)) all = QString::fromLatin1(file);
    if (all.startsWith(QChar(0xFEFF))) all.remove(0, 1);
    all.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    QList<SpeechLine> out;
    bool inside = false;
    const QStringList rows = all.split(QLatin1Char('\n'));
    for (int i = 0; i < rows.size(); ++i) {
        const auto m = times.match(rows[i]);
        if (m.hasMatch()) {
            out << SpeechLine{seconds(m, 1), seconds(m, 5), {}, false};
            inside = true;
        } else if (rows[i].trimmed().isEmpty()) {
            inside = false;
        } else if (inside) {
            // a number right before the next times belongs to that one (no empty line between them)
            if (number.match(rows[i].trimmed()).hasMatch() && i + 1 < rows.size() && times.match(rows[i + 1]).hasMatch()) continue;
            QString t = rows[i];
            t.remove(tags);
            t.replace(QStringLiteral("&lt;"), QStringLiteral("<")).replace(QStringLiteral("&gt;"), QStringLiteral(">"))
                .replace(QStringLiteral("&nbsp;"), QStringLiteral(" ")).replace(QStringLiteral("&amp;"), QStringLiteral("&"));
            t = t.simplified();
            if (!t.isEmpty()) out.last().text += (out.last().text.isEmpty() ? QString() : keepRows ? QStringLiteral("\n") : QStringLiteral(" ")) + t;
        }
    }
    out.removeIf([](const SpeechLine &l) { return l.text.isEmpty() || !(l.end > l.start); });
    std::stable_sort(out.begin(), out.end(), [](const SpeechLine &a, const SpeechLine &b) { return a.start < b.start; });
    for (int i = 0; i + 1 < out.size(); ++i)
        if (out[i].end > out[i + 1].start && out[i + 1].start > out[i].start) out[i].end = out[i + 1].start;
    if (error) *error = out.isEmpty() ? QStringLiteral("There are no subtitles in this file.") : QString();
    return out;
}

QByteArray SpeechLines::toSrt(const QList<SpeechLine> &lines)
{
    QString s;
    int n = 0;
    for (const SpeechLine &l : lines)
        s += QStringLiteral("%1\n%2 --> %3\n").arg(++n).arg(stamp(l.start), stamp(l.end)) + l.text + QStringLiteral("\n\n");
    return s.toUtf8();
}
