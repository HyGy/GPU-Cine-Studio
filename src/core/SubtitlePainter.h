#pragma once
#include <QColor>
#include <QFont>
#include <QImage>
#include <QQuickPaintedItem>
#include <QVariantMap>
#include <QVector>

// Draws a subtitle: over the monitors' pictures (SubtitleItem) and into the
// rendered picture (RenderEngine). One layout, made for a picture 1080 high and
// scaled, so lines break at the same words at every size.

struct SubtitleLook {
    QString place;              // top | middle | bottom
    double distance = 6;        // from that edge, percent of the picture's height
    double size = 5;            // of the letters, percent of the picture's height
    double background = 55;     // percent
    QColor colour;
    QFont font;
    // GUI thread. The keys are those of TranscriptStore.defaultLook.
    static SubtitleLook fromMap(const QVariantMap &look);
};

struct SubtitleLine { double start = 0, end = 0; QString text; };

namespace SubtitlePainter {
// Draws it onto a picture of this size. p = nullptr: only -> where its box is.
QRectF paint(QPainter *p, const QSizeF &picture, const SubtitleLook &look, const QString &text);
// Only the box, premultiplied; pos = where it belongs in the picture. Any thread.
QImage image(const QSize &picture, const SubtitleLook &look, const QString &text, QPoint *pos);
// A pipeline element that puts the lines (sorted, stream time) onto the pictures
// going through it: "overlaycomposition", with "gloverlaycompositor" behind it
// for pictures in GL memory. -> GstElement *, nullptr = an element is missing.
void *makeElement(const QSize &picture, const SubtitleLook &look, const QVector<SubtitleLine> &lines, bool gl);
}

class SubtitleItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QVariantMap look READ look WRITE setLook NOTIFY changed)
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY changed)
    Q_PROPERTY(QRectF box READ box NOTIFY changed)              // in the item
public:
    explicit SubtitleItem(QQuickItem *parent = nullptr);
    QVariantMap look() const { return m_look; }
    void setLook(const QVariantMap &look);
    QString text() const { return m_text; }
    void setText(const QString &text);
    QRectF box() const { return SubtitlePainter::paint(nullptr, size(), SubtitleLook::fromMap(m_look), m_text); }
    void paint(QPainter *p) override;
signals:
    void changed();
private:
    QVariantMap m_look;
    QString m_text;
};
