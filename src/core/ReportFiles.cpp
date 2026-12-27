#include "ReportFiles.h"

#include <QDateTime>
#include <QRegularExpression>
#include <QUrl>
#include <array>

namespace ReportFiles {

QString redacted(QString t, const QString &home, const QString &user, const QString &host)
{
    if (home.size() > 1) {
        const QString end = QStringLiteral("(?![\\w.-])");
        t.replace(QRegularExpression(QRegularExpression::escape(home) + end), QStringLiteral("~"));
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(home, "/"));
        if (encoded != home) t.replace(QRegularExpression(QRegularExpression::escape(encoded) + end), QStringLiteral("~"));
    }
    static const QRegularExpression homes(QStringLiteral("(/(?:home|media|run/media)/)[^/\\s\"']+"));
    t.replace(homes, QStringLiteral("\\1<user>"));
    // (common words as a name would only garble the text)
    static const QStringList common{QStringLiteral("root"), QStringLiteral("user"), QStringLiteral("admin"), QStringLiteral("linux"), QStringLiteral("ubuntu"),
                                    QStringLiteral("video"), QStringLiteral("audio"), QStringLiteral("test"), QStringLiteral("localhost")};
    for (const auto &[name, sign] : {qMakePair(host, QStringLiteral("<host>")), qMakePair(user, QStringLiteral("<user>"))})
        if (name.size() >= 3 && !common.contains(name.toLower()))
            t.replace(QRegularExpression(QStringLiteral("(?<![A-Za-z0-9])") + QRegularExpression::escape(name) + QStringLiteral("(?![A-Za-z0-9])")), sign);

    static const QRegularExpression named(QStringLiteral("^([ \\t]*\"?[\\w\\\\/.-]*(?:key(?!frame|board)|token|secret|passw|authorization|credential|cookie)[\\w\\\\/.-]*\"?[ \\t]*[=:][ \\t]*)\\S.*$"),
                                          QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    t.replace(named, QStringLiteral("\\1<removed>"));
    static const QRegularExpression keys(QStringLiteral("\\b(?:sk-[\\w-]{16,}|hf_\\w{16,}|gh[pousr]_\\w{16,}|github_pat_\\w{16,}|AIza[\\w-]{30,}|Bearer\\s+[\\w.~+/=-]{8,})"));
    t.replace(keys, QStringLiteral("<removed>"));
    static const QRegularExpression login(QStringLiteral("(\\w://)[^/\\s@]+@"));
    t.replace(login, QStringLiteral("\\1<removed>@"));
    static const QRegularExpression mail(QStringLiteral("\\b[\\w.+-]+@[\\w-]+(?:\\.[\\w-]+)*\\.[A-Za-z]{2,}\\b"));
    t.replace(mail, QStringLiteral("<e-mail>"));
    return t;
}

static quint32 crc32(const QByteArray &d)
{
    static const auto table = [] {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    quint32 c = 0xffffffffu;
    for (const char b : d) c = table[(c ^ quint8(b)) & 0xff] ^ (c >> 8);
    return ~c;
}

QByteArray zip(const QList<QPair<QString, QByteArray>> &files)
{
    QByteArray out, directory;
    auto put = [](QByteArray &to, quint32 v, int bytes) { for (int i = 0; i < bytes; ++i) to.append(char(v >> (8 * i))); };
    const QDateTime now = QDateTime::currentDateTime();
    const quint32 time = quint32(now.time().hour() << 11 | now.time().minute() << 5 | now.time().second() / 2);
    const quint32 date = quint32((now.date().year() - 1980) << 9 | now.date().month() << 5 | now.date().day());
    for (const auto &[name, data] : files) {
        // qCompress: 4 bytes of size + a zlib stream (2 bytes of header, deflate data, 4 bytes of checksum)
        const QByteArray z = qCompress(data, 9);
        const QByteArray packed = data.isEmpty() ? QByteArray() : z.mid(6, z.size() - 10);
        const QByteArray n = name.toUtf8();
        QByteArray common;
        put(common, 20, 2); put(common, 0x0800, 2); put(common, data.isEmpty() ? 0 : 8, 2);     // version, UTF-8 names, deflate
        put(common, time, 2); put(common, date, 2); put(common, crc32(data), 4);
        put(common, quint32(packed.size()), 4); put(common, quint32(data.size()), 4);
        put(common, quint32(n.size()), 2); put(common, 0, 2);
        put(directory, 0x02014b50, 4); put(directory, 20, 2);
        directory += common;
        put(directory, 0, 2); put(directory, 0, 2); put(directory, 0, 2); put(directory, 0, 4); put(directory, quint32(out.size()), 4);
        directory += n;
        put(out, 0x04034b50, 4);
        out += common + n + packed;
    }
    const quint32 at = quint32(out.size());
    out += directory;
    put(out, 0x06054b50, 4); put(out, 0, 4);
    put(out, quint32(files.size()), 2); put(out, quint32(files.size()), 2);
    put(out, quint32(directory.size()), 4); put(out, at, 4); put(out, 0, 2);
    return out;
}

} // namespace ReportFiles
