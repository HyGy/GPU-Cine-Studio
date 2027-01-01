#include <gio/gio.h>    // before Qt: it uses the word "signals"

#include "AiArchive.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QtEndian>
#include <cstring>
#include <memory>

namespace AiArchive {

bool isSafeName(const QString &name)
{
    if (name.isEmpty() || name.startsWith(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) return false;
    for (const QChar c : name) if (c.unicode() < 32 || c.unicode() == 127) return false;
    return !name.split(QLatin1Char('/')).contains(QLatin1String(".."));
}

bool isSafeLink(const QString &name, const QString &target)
{
    if (!isSafeName(name) || target.isEmpty() || target.startsWith(QLatin1Char('/'))
        || target.contains(QLatin1Char('\\'))) return false;
    int depth = int(name.split(QLatin1Char('/'), Qt::SkipEmptyParts).size()) - 1;
    for (const QString &part : target.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String("..")) { if (--depth < 0) return false; }
        else if (part != QLatin1String(".")) ++depth;
    }
    return true;
}

namespace {
struct Unref { void operator()(gpointer o) const { if (o) g_object_unref(o); } };
template <class T> using Ref = std::unique_ptr<T, Unref>;

const QString kBroken = QStringLiteral("The archive is damaged.");
const QString kTooBig = QStringLiteral("The archive is bigger than expected.");
QString unsafe(const QString &name) { return QStringLiteral("The archive has an unsafe entry: ") + name.left(200); }

bool readAll(GInputStream *in, char *to, qint64 n)
{
    gsize got = 0;
    return g_input_stream_read_all(in, to, gsize(n), &got, nullptr, nullptr) && qint64(got) == n;
}

// What is written, and the rules for it.
struct Output {
    QDir dest;
    QList<QRegularExpression> wanted;
    const std::atomic_bool *cancel;
    Result result;
    QByteArray buf = QByteArray(256 * 1024, Qt::Uninitialized);

    bool wants(const QString &name) const
    {
        for (const QRegularExpression &re : wanted) if (re.match(name).hasMatch()) return true;
        return false;
    }
    // "" = fine. Never over or through something that is there already.
    QString open(const QString &name, QFile *out)
    {
        const QString flat = name.section(QLatin1Char('/'), -1);
        if (flat.isEmpty() || result.files.contains(flat)) return unsafe(name);
        out->setFileName(dest.filePath(flat));
        if (!out->open(QIODevice::WriteOnly | QIODevice::NewOnly)) return cannotWrite();
        result.files << flat;
        return {};
    }
    QString link(const QString &name, const QString &target)
    {
        const QString flat = name.section(QLatin1Char('/'), -1);
        if (flat.isEmpty() || result.files.contains(flat) || target.contains(QLatin1Char('/'))
            || target == QLatin1String(".") || target == QLatin1String("..")) return unsafe(name);
        if (!QFile::link(target, dest.filePath(flat))) return cannotWrite();
        result.files << flat;
        return {};
    }
    // `size` bytes from the stream to the file (or nowhere), then `pad` more.
    QString copy(GInputStream *in, qint64 size, qint64 pad, QFile *out)
    {
        for (qint64 left = size + pad, data = size; left > 0;) {
            if (cancel && cancel->load()) return QStringLiteral("Cancelled.");
            const qint64 n = qMin<qint64>(left, buf.size()), use = qMin(n, data);
            if (!readAll(in, buf.data(), n)) return kBroken;
            if (out->isOpen() && use > 0 && out->write(buf.constData(), use) != use) return cannotWrite();
            left -= n;
            data -= use;
        }
        return out->isOpen() && !out->flush() ? cannotWrite() : QString();
    }
    QString cannotWrite() const { return QStringLiteral("Cannot write to ") + dest.path(); }
};

// ---- .tar.gz ---------------------------------------------------------------

QString field(const char *p, int len) { return QString::fromUtf8(p, qsizetype(qstrnlen(p, size_t(len)))); }

qint64 octal(const char *p, int len)
{
    bool ok = false;
    const qint64 v = QByteArray(p, qsizetype(qstrnlen(p, size_t(len)))).trimmed().toLongLong(&ok, 8);
    return ok ? v : -1;
}

bool checksumOk(const char *h)
{
    qint64 sum = 0;
    for (int i = 0; i < 512; ++i) sum += (i >= 148 && i < 156) ? ' ' : uchar(h[i]);
    return sum == octal(h + 148, 8);
}

QString untar(const QString &archive, qint64 maxBytes, Output *out)
{
    Ref<GFile> file(g_file_new_for_path(QFile::encodeName(archive).constData()));
    Ref<GFileInputStream> raw(g_file_read(file.get(), nullptr, nullptr));
    if (!raw) return QStringLiteral("The archive cannot be opened.");
    Ref<GZlibDecompressor> gz(g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP));
    Ref<GInputStream> in(g_converter_input_stream_new(G_INPUT_STREAM(raw.get()), G_CONVERTER(gz.get())));
    for (qint64 total = 0;;) {
        char h[512];
        if (!readAll(in.get(), h, 512)) return kBroken;     // also a missing end mark
        bool zero = true;
        for (const char c : h) zero = zero && c == 0;
        if (zero) return {};
        if (!checksumOk(h)) return kBroken;

        const qint64 size = octal(h + 124, 12);
        const char type = h[156];
        const QString prefix = memcmp(h + 257, "ustar", 5) == 0 ? field(h + 345, 155) : QString();
        const QString name = (prefix.isEmpty() ? QString() : prefix + QLatin1Char('/')) + field(h, 100);
        const QString target = field(h + 157, 100);
        const bool isFile = type == '0' || type == 0, isLink = type == '2', isHard = type == '1';
        const bool isComment = type == 'x' || type == 'g';  // extra attributes, not used
        if (size < 0) return kBroken;
        if (!isFile && !isLink && !isHard && !isComment && type != '5')
            return QStringLiteral("The archive has an entry of an unknown kind.");
        if (!isComment && (!isSafeName(name) || (isLink && !isSafeLink(name, target)) || (isHard && !isSafeName(target))))
            return unsafe(name);
        if (size > maxBytes - total) return kTooBig;
        total += size;

        QFile to;
        QString why;
        if (out->wants(name)) {
            if (isHard) return unsafe(name);
            if (isLink) why = out->link(name, target);
            else if (isFile) why = out->open(name, &to);
        }
        if (why.isEmpty()) why = out->copy(in.get(), size, (512 - size % 512) % 512, &to);
        if (!why.isEmpty()) return why;
    }
}

// ---- .zip ------------------------------------------------------------------

template <class T> T le(const uchar *p) { return qFromLittleEndian<T>(p); }

QString unzip(const QString &archive, qint64 maxBytes, Output *out)
{
    QFile f(archive);
    if (!f.open(QIODevice::ReadOnly)) return QStringLiteral("The archive cannot be opened.");
    const qint64 len = f.size();
    const uchar *d = len >= 22 ? f.map(0, len) : nullptr;
    if (!d) return kBroken;
    // the end record: at the very end, a comment may follow it
    qint64 end = len - 22;
    while (end >= 0 && end > len - 22 - 65536 && le<quint32>(d + end) != 0x06054b50u) --end;
    if (end < 0 || le<quint32>(d + end) != 0x06054b50u) return kBroken;
    const int count = le<quint16>(d + end + 10);
    qint64 at = le<quint32>(d + end + 16);
    qint64 total = 0;
    for (int i = 0; i < count; ++i) {
        if (at + 46 > end || le<quint32>(d + at) != 0x02014b50u) return kBroken;
        const quint16 flags = le<quint16>(d + at + 8), method = le<quint16>(d + at + 10);
        const qint64 packed = le<quint32>(d + at + 20), size = le<quint32>(d + at + 24);
        const qint64 nameLen = le<quint16>(d + at + 28);
        const qint64 next = at + 46 + nameLen + le<quint16>(d + at + 30) + le<quint16>(d + at + 32);
        const quint32 mode = le<quint32>(d + at + 38) >> 16;    // Unix permissions, when made there
        const qint64 local = le<quint32>(d + at + 42);
        if (next > end) return kBroken;
        const QString name = QString::fromUtf8(reinterpret_cast<const char *>(d + at + 46), nameLen);
        at = next;
        if (!isSafeName(name)) return unsafe(name);
        if (size > maxBytes - total) return kTooBig;
        total += size;
        if (name.endsWith(QLatin1Char('/')) || !out->wants(name)) continue;
        if ((mode & 0170000) != 0 && (mode & 0170000) != 0100000) return unsafe(name);     // a link or a device
        if ((flags & 1) || (method != 0 && method != 8)) return QStringLiteral("The archive has an entry of an unknown kind.");
        if (local + 30 > len || le<quint32>(d + local) != 0x04034b50u) return kBroken;
        const qint64 data = local + 30 + le<quint16>(d + local + 26) + le<quint16>(d + local + 28);
        if (data + packed > len || (method == 0 && packed != size)) return kBroken;

        QFile to;
        QString why = out->open(name, &to);
        if (!why.isEmpty()) return why;
        Ref<GInputStream> in(g_memory_input_stream_new_from_data(d + data, gssize(packed), nullptr));
        if (method == 8) {
            Ref<GZlibDecompressor> z(g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_RAW));
            in.reset(g_converter_input_stream_new(in.get(), G_CONVERTER(z.get())));
        }
        why = out->copy(in.get(), size, 0, &to);
        if (!why.isEmpty()) return why;
    }
    return {};
}
}

Result extract(const QString &archive, const QString &destDir, const QStringList &take,
               qint64 maxBytes, const std::atomic_bool *cancel)
{
    Output out{QDir(destDir), {}, cancel, {}};
    for (const QString &t : take)
        out.wanted << QRegularExpression(QRegularExpression::wildcardToRegularExpression(t));
    const bool zip = archive.endsWith(QLatin1String(".zip")) || archive.endsWith(QLatin1String(".whl"));
    const QString error = zip ? unzip(archive, maxBytes, &out) : untar(archive, maxBytes, &out);
    return {error, error.isEmpty() ? out.result.files : QStringList()};
}

QByteArray gunzip(const QString &path, qint64 maxBytes, QString *error)
{
    const Ref<GFile> file(g_file_new_for_path(QFile::encodeName(path).constData()));
    const Ref<GFileInputStream> raw(g_file_read(file.get(), nullptr, nullptr));
    if (!raw) { *error = QStringLiteral("The file cannot be read."); return {}; }
    const Ref<GZlibDecompressor> how(g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_GZIP));
    const Ref<GInputStream> in(g_converter_input_stream_new(G_INPUT_STREAM(raw.get()), G_CONVERTER(how.get())));
    QByteArray all, part(1 << 20, Qt::Uninitialized);
    for (;;) {
        const gssize n = g_input_stream_read(in.get(), part.data(), gsize(part.size()), nullptr, nullptr);
        if (n == 0) return all;
        if (n < 0 || all.size() + n > maxBytes) { *error = n < 0 ? kBroken : kTooBig; return {}; }
        all.append(part.constData(), n);
    }
}
}
