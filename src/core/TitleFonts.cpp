#include <fontconfig/fontconfig.h>
#include <pango/pangocairo.h>       // (before Qt: its headers use "signals" as a name)

#include "core/TitleFonts.h"

#include <QSet>

#include <algorithm>
#include <cstdlib>

namespace {

PangoFontFamily *findFamily(PangoFontMap *map, const QString &name)
{
    PangoFontFamily **list = nullptr, *found = nullptr;
    int n = 0;
    pango_font_map_list_families(map, &list, &n);
    for (int i = 0; i < n && !found; i++)
        if (QString::fromUtf8(pango_font_family_get_name(list[i])).compare(name, Qt::CaseInsensitive) == 0) found = list[i];
    g_free(list);           // the families belong to the map
    return found;
}

QList<PangoFontFace *> facesOf(PangoFontFamily *family)
{
    PangoFontFace **list = nullptr;
    int n = 0;
    pango_font_family_list_faces(family, &list, &n);
    QList<PangoFontFace *> out;
    for (int i = 0; i < n; i++) out.append(list[i]);
    g_free(list);           // the faces belong to the family
    return out;
}

QString faceName(PangoFontFace *face) { return QString::fromUtf8(pango_font_face_get_face_name(face)); }

} // namespace

TitleFonts::~TitleFonts()
{
    if (m_map) g_object_unref(m_map);
}

PangoFontMap *TitleFonts::map()
{
    if (!m_map) m_map = pango_cairo_font_map_new();
    return m_map;
}

QStringList TitleFonts::families()
{
    PangoFontFamily **list = nullptr;
    int n = 0;
    pango_font_map_list_families(map(), &list, &n);
    QStringList out;
    for (int i = 0; i < n; i++) {
        const QString name = QString::fromUtf8(pango_font_family_get_name(list[i]));
        if (!name.isEmpty() && !name.startsWith(QLatin1Char('.'))) out.append(name);
    }
    g_free(list);
    out.removeDuplicates();
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) { return a.compare(b, Qt::CaseInsensitive) < 0; });
    return out;
}

QStringList TitleFonts::familiesFor(const QString &text)
{
    FcCharSet *letters = FcCharSetCreate();
    FcCharSetAddChar(letters, 'a');
    for (const uint c : text.toUcs4())
        if (QChar::isLetterOrNumber(c)) FcCharSetAddChar(letters, c);
    FcPattern *wanted = FcPatternCreate();
    FcPatternAddCharSet(wanted, FC_CHARSET, letters);
    FcObjectSet *what = FcObjectSetBuild(FC_FAMILY, nullptr);
    FcFontSet *found = FcFontList(nullptr, wanted, what);
    // (names that fontconfig itself resolves: they always have the letters)
    QSet<QString> able{QStringLiteral("Sans"), QStringLiteral("Serif"), QStringLiteral("Monospace"), QStringLiteral("System-ui")};
    for (int i = 0; found && i < found->nfont; i++) {
        FcChar8 *name = nullptr;
        for (int k = 0; FcPatternGetString(found->fonts[i], FC_FAMILY, k, &name) == FcResultMatch; k++)
            able.insert(QString::fromUtf8(reinterpret_cast<const char *>(name)));
    }
    if (found) FcFontSetDestroy(found);
    FcObjectSetDestroy(what);
    FcPatternDestroy(wanted);
    FcCharSetDestroy(letters);
    QStringList out = families();
    out.removeIf([&able](const QString &f) { return !able.contains(f); });
    return out;
}

QStringList TitleFonts::styles(const QString &family)
{
    QStringList out;
    if (PangoFontFamily *f = findFamily(map(), family))
        for (PangoFontFace *face : facesOf(f)) out.append(faceName(face));
    out.removeDuplicates();
    return out;
}

QString TitleFonts::describe(const QString &family, const QString &style, int size)
{
    PangoFontFamily *f = findFamily(map(), family);
    const QList<PangoFontFace *> faces = f ? facesOf(f) : QList<PangoFontFace *>();
    if (faces.isEmpty()) return QString();
    PangoFontFace *face = nullptr;
    for (PangoFontFace *x : faces)
        if (!face && faceName(x).compare(style, Qt::CaseInsensitive) == 0) face = x;
    for (const char *plain : {"Regular", "Normal", "Book"})
        for (PangoFontFace *x : faces)
            if (!face && faceName(x) == QLatin1String(plain)) face = x;
    if (!face) face = faces.first();
    PangoFontDescription *d = pango_font_face_describe(face);
    pango_font_description_set_size(d, std::max(1, size) * PANGO_SCALE);
    char *text = pango_font_description_to_string(d);
    const QString out = QString::fromUtf8(text);
    g_free(text);
    pango_font_description_free(d);
    return out;
}

QVariantMap TitleFonts::parse(const QString &description)
{
    PangoFontDescription *d = pango_font_description_from_string(description.toUtf8().constData());
    const char *name = pango_font_description_get_family(d);
    QString family = QString::fromUtf8(name ? name : "Sans").section(QLatin1Char(','), 0, 0).trimmed();
    const int size = pango_font_description_get_size(d) / PANGO_SCALE;
    QString style;
    PangoFontFamily *f = findFamily(map(), family);
    if (f) {
        family = QString::fromUtf8(pango_font_family_get_name(f));
        // the family's style that is the nearest to what is asked for
        int best = -1;
        for (PangoFontFace *face : facesOf(f)) {
            PangoFontDescription *x = pango_font_face_describe(face);
            int away = std::abs(int(pango_font_description_get_weight(x)) - int(pango_font_description_get_weight(d)));
            if (pango_font_description_get_style(x) != pango_font_description_get_style(d)) away += 2000;
            away += 300 * std::abs(int(pango_font_description_get_stretch(x)) - int(pango_font_description_get_stretch(d)));
            pango_font_description_free(x);
            if (best < 0 || away < best) { best = away; style = faceName(face); }
        }
    }
    const bool bold = pango_font_description_get_weight(d) >= PANGO_WEIGHT_SEMIBOLD, italic = pango_font_description_get_style(d) != PANGO_STYLE_NORMAL;
    pango_font_description_free(d);
    return {{QStringLiteral("bold"), bold}, {QStringLiteral("italic"), italic}, {QStringLiteral("family"), family}, {QStringLiteral("style"), style},
            {QStringLiteral("size"), size > 0 ? size : 36}, {QStringLiteral("installed"), f != nullptr}};
}
