#ifndef TITLEHIGHLIGHTER_H
#define TITLEHIGHLIGHTER_H

#include <QQuickTextDocument>
#include <QSyntaxHighlighter>
#include <QVariantList>

// Shows a title's formatted words (TitleSpans.js) in the text field of the Title
// tab. The field itself holds plain text: the look is not part of the document.
class TitleHighlighter : public QSyntaxHighlighter
{
    Q_OBJECT
    Q_PROPERTY(QQuickTextDocument *field READ field WRITE setField NOTIFY changed)
    Q_PROPERTY(QVariantList spans READ spans WRITE setSpans NOTIFY changed)
    Q_PROPERTY(bool bold READ bold WRITE setBold NOTIFY changed)        // of the title's font
    Q_PROPERTY(bool italic READ italic WRITE setItalic NOTIFY changed)
public:
    explicit TitleHighlighter(QObject *parent = nullptr) : QSyntaxHighlighter(parent) {}
    QQuickTextDocument *field() const { return m_field; }
    void setField(QQuickTextDocument *f) { m_field = f; setDocument(f ? f->textDocument() : nullptr); emit changed(); }
    QVariantList spans() const { return m_spans; }
    void setSpans(const QVariantList &s) { if (s != m_spans) { m_spans = s; again(); } }
    bool bold() const { return m_bold; }
    void setBold(bool b) { if (b != m_bold) { m_bold = b; again(); } }
    bool italic() const { return m_italic; }
    void setItalic(bool i) { if (i != m_italic) { m_italic = i; again(); } }

signals:
    void changed();

protected:
    void highlightBlock(const QString &text) override;

private:
    void again() { rehighlight(); emit changed(); }
    QQuickTextDocument *m_field = nullptr;
    QVariantList m_spans;
    bool m_bold = false, m_italic = false;
};

#endif // TITLEHIGHLIGHTER_H
