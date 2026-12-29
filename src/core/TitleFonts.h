#ifndef TITLEFONTS_H
#define TITLEFONTS_H

#include <QObject>
#include <QStringList>
#include <QVariantMap>

typedef struct _PangoFontMap PangoFontMap;

// The fonts a title can have, from Pango itself: the title's "font-desc" is a
// Pango description, so exactly what is listed here can also be drawn.
class TitleFonts : public QObject
{
    Q_OBJECT
public:
    explicit TitleFonts(QObject *parent = nullptr) : QObject(parent) {}
    ~TitleFonts() override;

    Q_INVOKABLE QStringList families();
    Q_INVOKABLE QStringList familiesFor(const QString &text);   // only those that have its letters
    Q_INVOKABLE QStringList styles(const QString &family);      // "Regular", "Bold Italic" ...
    // "" for a family that is not there. An unknown style gives the family's first one.
    Q_INVOKABLE QString describe(const QString &family, const QString &style, int size);
    // { family, style, size, installed, bold, italic }
    Q_INVOKABLE QVariantMap parse(const QString &description);

private:
    PangoFontMap *map();
    PangoFontMap *m_map = nullptr;
};

#endif // TITLEFONTS_H
