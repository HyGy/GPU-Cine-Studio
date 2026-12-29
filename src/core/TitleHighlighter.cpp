#include "core/TitleHighlighter.h"

#include <QColor>
#include <QTextCharFormat>

void TitleHighlighter::highlightBlock(const QString &text)
{
    const auto look = [this](const QVariantMap &s) {
        QTextCharFormat f;
        f.setFontWeight(s.value(QStringLiteral("b"), m_bold).toBool() ? QFont::Bold : QFont::Normal);
        f.setFontItalic(s.value(QStringLiteral("i"), m_italic).toBool());
        f.setFontUnderline(s.value(QStringLiteral("u")).toBool());
        const QColor c(s.value(QStringLiteral("color")).toString());
        if (c.isValid()) f.setForeground(c);
        return f;
    };
    setFormat(0, int(text.length()), look({}));
    const int start = currentBlock().position(), end = start + int(text.length());
    for (const QVariant &v : std::as_const(m_spans)) {
        const QVariantMap s = v.toMap();
        const int from = std::max(start, s.value(QStringLiteral("from")).toInt()), to = std::min(end, s.value(QStringLiteral("to")).toInt());
        if (to > from) setFormat(from - start, to - from, look(s));
    }
}
