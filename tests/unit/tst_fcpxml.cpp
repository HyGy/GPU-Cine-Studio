// FcpxmlFormat: our timelines -> .fcpxml -> our timelines, files as Final Cut
// Pro writes them, and broken files. With GCS_FCPXML_DUMP=<folder> the written
// files are left there, to be checked against Apple's DTD (which is not ours
// to keep here).
#include <QtTest>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include "core/FcpxmlFormat.h"

static QJsonObject clip(const QString &id, const QString &track, double start, double dur, double src, const QString &path = "/m/a b#1 é.mov")
{
    const bool audio = track.startsWith('A');
    return {{"clipId", id}, {"trackId", track}, {"itemName", id}, {"itemPath", path}, {"startTime", start}, {"durationSeconds", dur},
            {"sourceOffset", src}, {"hasVideo", !audio}, {"hasAudio", audio}, {"hasTransition", false}, {"effects", ""},
            {"clipKind", ""}, {"titleParams", ""}, {"linkedClipId", ""}};
}
static void join(QJsonObject &a, const QJsonObject &b, double dur, double cut, const char *type = "crossfade")
{
    a["hasTransition"] = true; a["transitionDuration"] = dur; a["transitionCutOffset"] = cut; a["transitionType"] = type; a["transitionOriginalBId"] = b["clipId"];
}
static void link(QJsonObject &a, QJsonObject &b) { a["linkedClipId"] = b["clipId"]; b["linkedClipId"] = a["clipId"]; }
static QJsonObject track(const QString &id, const QJsonObject &more = {})
{
    QJsonObject t{{"trackId", id}, {"type", id.startsWith('A') ? "audio" : "video"}, {"hidden", false}, {"muted", false}, {"volume", 1.0}};
    for (auto it = more.begin(); it != more.end(); ++it) t[it.key()] = it.value();
    return t;
}
static QJsonObject timeline(const QString &fps, const QJsonArray &clips, const QJsonArray &tracks = {track("V2"), track("V1"), track("A1"), track("A2")},
                            const char *id = "tl1", bool inner = false)
{
    return {{"id", id}, {"inner", inner}, {"name", QString("Day & <") + id + ">"}, {"settings", QJsonObject{{"width", 1920}, {"height", 1080}, {"fps", fps}}},
            {"state", QJsonObject{{"tracks", tracks}, {"clips", clips}, {"masterVolume", 1.0}}}};
}
static const QJsonObject kMedia{{"/m/a b#1 é.mov", QJsonObject{{"duration", 60}, {"width", 1280}, {"height", 720}, {"fps", "25.00 fps"}, {"hasVideo", true}, {"hasAudio", true}}}};

static QString write(const QJsonArray &t, const char *name, QStringList *notes = nullptr)
{
    const QJsonObject w = FcpxmlFormat::write(t, kMedia, "My \"project\"", 30);
    if (!w["ok"].toBool()) { qWarning() << w["error"].toString(); return {}; }
    if (notes) for (const auto &n : w["notes"].toArray()) *notes << n.toString();
    const QString d = qEnvironmentVariable("GCS_FCPXML_DUMP"), xml = w["xml"].toString();
    if (!d.isEmpty()) {
        QFile f(d + "/" + name + ".fcpxml");
        if (f.open(QIODevice::WriteOnly)) f.write(xml.toUtf8());
    }
    QXmlStreamReader r(xml);
    while (!r.atEnd()) r.readNext();
    if (r.hasError()) { qWarning() << r.errorString(); return {}; }
    return xml;
}
static QJsonArray readBack(const QString &xml) { return FcpxmlFormat::read(xml.toUtf8(), "/x")["timelines"].toArray(); }
static QJsonArray clips(const QJsonValue &t) { return t.toObject()["state"].toObject()["clips"].toArray(); }
static QJsonObject byName(const QJsonArray &list, const QString &name, const QString &track = {})
{
    for (const auto &c : list)
        if (c.toObject()["itemName"].toString() == name && (track.isEmpty() || c.toObject()["trackId"].toString() == track)) return c.toObject();
    return {};
}
static bool same(const QJsonArray &got, const QJsonArray &was, double eps = 1e-6)
{
    if (got.size() != was.size()) { qWarning() << got.size() << "clips, not" << was.size(); return false; }
    for (const auto &v : was) {
        const QJsonObject w = v.toObject(), g = byName(got, w["itemName"].toString(), w["trackId"].toString());
        for (const char *k : {"startTime", "durationSeconds", "sourceOffset"})
            if (qAbs(g[k].toDouble(-1) - w[k].toDouble()) > eps) { qWarning() << w["itemName"].toString() << k << g[k] << w[k]; return false; }
        for (const char *k : {"itemPath", "trackId", "hasTransition"})
            if (g[k] != w[k]) { qWarning() << w["itemName"].toString() << k << g[k] << w[k]; return false; }
        if (w["hasTransition"].toBool() && qAbs(g["transitionDuration"].toDouble() - w["transitionDuration"].toDouble()) > eps) return false;
    }
    return true;
}
static QByteArray doc(const QByteArray &resources, const QByteArray &spine, const QByteArray &sequence = "format=\"r1\"")
{
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE fcpxml>\n<fcpxml version=\"1.10\"><resources>"
           "<format id=\"r1\" name=\"FFVideoFormat1080p25\" frameDuration=\"100/2500s\" width=\"1920\" height=\"1080\"/>"
           + resources + "</resources><library><event name=\"e\"><project name=\"P\"><sequence " + sequence + "><spine>" + spine
           + "</spine></sequence></project></event></library></fcpxml>";
}
static const QByteArray kAssets =
    "<asset id=\"a\" name=\"a\" start=\"3600s\" duration=\"100s\" hasVideo=\"1\" hasAudio=\"1\" format=\"r1\"><media-rep kind=\"proxy-media\" src=\"file:///p/a.mov\"/>"
    "<media-rep kind=\"original-media\" src=\"file:///m/a%20b.mov\"/></asset>"
    "<asset id=\"s\" name=\"s\" start=\"0s\" duration=\"50s\" hasAudio=\"1\" src=\"file:///m/s.wav\"/>";

class TstFcpxml : public QObject
{
    Q_OBJECT
private slots:
    void roundTrip_data()
    {
        QTest::addColumn<QString>("fps");
        QTest::addColumn<double>("rate");
        QTest::newRow("25") << "25" << 25.0;
        QTest::newRow("23.98") << "23.98" << 24000.0 / 1001;
        QTest::newRow("59.94") << "59.94" << 60000.0 / 1001;
    }
    void roundTrip()
    {
        QFETCH(QString, fps);
        QFETCH(double, rate);
        const double f = 1.0 / rate;
        // V1: a gap, A and B with sound under a dissolve; V2: C and D with a wipe over the cut and past V1's end; A2: music
        QJsonObject a = clip("A", "V1", 10 * f, 100 * f, 30 * f), b = clip("B", "V1", 90 * f, 60 * f, 50 * f), as = clip("A", "A1", 10 * f, 100 * f, 30 * f),
                    bs = clip("B", "A1", 90 * f, 60 * f, 50 * f), c = clip("C", "V2", 60 * f, 80 * f, 20 * f), d = clip("D", "V2", 130 * f, 60 * f, 25 * f),
                    m = clip("M", "A2", 0, 200 * f, 0, "/m/music.wav"), x = clip("X", "V1", 170 * f, 5 * f, 0);
        as["clipId"] = "As"; bs["clipId"] = "Bs";
        link(a, as); link(b, bs);
        join(a, b, 20 * f, 8 * f); join(as, bs, 20 * f, 8 * f); join(c, d, 10 * f, 5 * f, "bar-wipe-lr");
        const QJsonArray all{a, b, as, bs, c, d, m, x};
        QStringList notes;
        const QString xml = write({timeline(fps, all)}, qPrintable("rt_" + fps), &notes);
        QVERIFY(!xml.isEmpty());
        QCOMPARE(notes, QStringList{"Wipes become dissolves."});
        QVERIFY(xml.contains("src=\"file:///m/a%20b%231%20%C3%A9.mov\""));
        if (fps == "23.98") QVERIFY(xml.contains("frameDuration=\"1001/24000s\""));
        QCOMPARE(xml.count("<asset "), 2);
        QVERIFY(xml.indexOf("<library>") > 0 && xml.indexOf("<library>") < xml.indexOf("<event "));   // DaVinci Resolve needs it
        QCOMPARE(xml.count("<transition "), 2);                    // picture and sound of A | B together
        const QJsonArray t = readBack(xml);
        QCOMPARE(t.size(), 1);
        QCOMPARE(t[0].toObject()["name"].toString(), QString("Day & <tl1>"));
        QCOMPARE(t[0].toObject()["settings"].toObject()["fps"].toString(), fps);
        QCOMPARE(t[0].toObject()["settings"].toObject()["width"].toInt(), 1920);
        QVERIFY(same(clips(t[0]), all));
        const QJsonObject na = byName(clips(t[0]), "A", "V1"), ns = byName(clips(t[0]), "A", "A1");
        QCOMPARE(na["linkedClipId"], ns["clipId"]);
        QVERIFY(qAbs(na["transitionCutOffset"].toDouble() - 8 * f) < 1e-6);
        QCOMPARE(na["transitionOriginalBId"], byName(clips(t[0]), "B", "V1")["clipId"]);
        QCOMPARE(byName(clips(t[0]), "C")["transitionType"].toString(), QString("crossfade"));
    }

    void clipSpeed()
    {
        // 200% dissolves into 80% (its beginning is no whole frame there), with sound; a slow one above
        const double f = 0.04;
        QJsonObject a = clip("A", "V1", 0, 100 * f, 31 * f), as = clip("A", "A1", 0, 100 * f, 31 * f),
                    b = clip("B", "V1", 80 * f, 60 * f, 51 * f), bs = clip("B", "A1", 80 * f, 60 * f, 51 * f), c = clip("C", "V2", 90 * f, 30 * f, 7 * f);
        as["clipId"] = "As"; bs["clipId"] = "Bs";
        a["speed"] = as["speed"] = 2; b["speed"] = bs["speed"] = 0.8; c["speed"] = 0.5;
        link(a, as); link(b, bs); join(a, b, 20 * f, 10 * f); join(as, bs, 20 * f, 10 * f);
        QStringList notes;
        const QString xml = write({timeline("25", {a, as, b, bs, c})}, "speed", &notes);
        QCOMPARE(notes.size(), 0);
        QCOMPARE(xml.count("<timeMap>"), 3);                      // A and B with their sound, C
        const QJsonArray back = clips(readBack(xml)[0]);
        QVERIFY(same(back, {a, as, b, bs, c}));
        for (const QJsonObject &o : {a, b, c}) QCOMPARE(byName(back, o["itemName"].toString())["speed"].toDouble(), o["speed"].toDouble());
        QCOMPARE(byName(back, "A", "A1")["speed"].toDouble(), 2.0);
        // a frozen picture: normal speed, and a note
        const QJsonObject r = FcpxmlFormat::read(QString(xml).replace(QRegularExpression("(<timept [^>]*value=\")[^\"]*"), "\\1 5s").toUtf8(), "/x");
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        QVERIFY(QJsonDocument(r["notes"].toArray()).toJson().contains("normal speed"));
    }
    void soundCutApart()
    {
        // the sound of A runs on under B (an L cut); B's own is on another track
        QJsonObject a = clip("A", "V1", 0, 4, 1), as = clip("A", "A1", 0, 6, 1), b = clip("B", "V1", 4, 4, 0), bs = clip("B", "A2", 4, 4, 0);
        as["clipId"] = "As"; bs["clipId"] = "Bs";
        link(a, as); link(b, bs);
        const QJsonArray all{a, as, b, bs};
        const QString xml = write({timeline("25", all)}, "apart");
        QCOMPARE(xml.count("srcEnable=\"audio\""), 2);
        QCOMPARE(xml.count("srcEnable=\"video\""), 0);
        QCOMPARE(xml.count("<video "), 2);
        QCOMPARE(xml.count("<asset "), 2);              // with its picture, and as a sound only
        QCOMPARE(xml.count("hasVideo=\"1\""), 1);
        QVERIFY(same(clips(readBack(xml)[0]), all));
        // a dissolve on the picture only: the pairs are kept apart too
        QJsonObject c = clip("C", "V1", 0, 4, 1), cs = clip("C", "A1", 0, 4, 1), d = clip("D", "V1", 3, 4, 1), ds = clip("D", "A1", 4, 3, 2);
        cs["clipId"] = "Cs"; ds["clipId"] = "Ds";
        link(c, cs); link(d, ds); join(c, d, 1, 0.52);
        QVERIFY(same(clips(readBack(write({timeline("25", {c, cs, d, ds})}, "picture_only"))[0]), {c, cs, d, ds}));
    }

    void leftOut()
    {
        QJsonObject t = clip("T", "V2", 0, 2, 0, ""), g = clip("G", "V1", 0, 2, 0), v = clip("V", "A1", 0, 2, 0), k = clip("K", "A2", 0, 2, 0);
        t["clipKind"] = "title";
        g["effects"] = "[{\"type\":\"grade\"}]";
        v["effects"] = "[{\"type\":\"volume\",\"enabled\":true,\"params\":{\"volume\":0.5}}]";
        k["effects"] = "[{\"type\":\"volume\",\"enabled\":true,\"params\":{\"volume\":{\"kf\":[]}}}]";
        QStringList notes;
        const QString xml = write({timeline("25", {t, g, v, k}, {track("V2"), track("V1", {{"hidden", true}}), track("A1", {{"volume", 0.5}}), track("A2", {{"muted", true}, {"pan", 0.5}})})},
                                  "left_out", &notes);
        for (const char *n : {"Titles", "Effects", "Volume keyframes", "Track pan"}) QVERIFY2(notes.join('|').contains(n), n);
        QCOMPARE(notes.size(), 4);
        QVERIFY(xml.contains("amount=\"-12.04dB\""));                 // clip x track
        const QJsonObject r = readBack(xml)[0].toObject();
        const QJsonArray tr = r["state"].toObject()["tracks"].toArray();
        QCOMPARE(tr.size(), 3);                                        // V1, A1, A2
        QVERIFY(tr[0].toObject()["hidden"].toBool());
        QVERIFY(tr[2].toObject()["muted"].toBool());
        const QJsonObject e = QJsonDocument::fromJson(byName(clips(r), "V")["effects"].toString().toUtf8()).array()[0].toObject();
        QCOMPARE(e["type"].toString(), QString("volume"));
        QVERIFY(qAbs(e["params"].toObject()["volume"].toDouble() - 0.25) < 1e-3);
        QCOMPARE(byName(clips(r), "K")["effects"].toString(), QString());
    }

    void severalAndNested()
    {
        const auto nest = [](const char *id, const char *tr, double at, double dur, double src, const char *ref) {
            QJsonObject c = clip(id, tr, at, dur, src, "");
            c["clipKind"] = "timeline"; c["timelineRef"] = ref; return c; };
        QJsonObject as = clip("A", "A1", 0, 6, 1);
        const QJsonObject deep = timeline("25", {clip("D", "V1", 0, 2, 0)}, {track("V1"), track("A1")}, "Deep", true);
        const QJsonObject day = timeline("25", {clip("A", "V1", 0, 6, 1), as, nest("n", "V2", 1, 2, 0, "Deep")}, {track("V2"), track("V1"), track("A1")}, "Day", true);
        QJsonObject m1 = nest("m1", "V1", 0, 6, 0, "Day"), m2 = nest("m2", "V1", 4, 4, 2, "Day"), s1 = nest("m1", "A1", 0, 6, 0, "Day");
        s1["clipId"] = "s1";
        join(m1, m2, 2, 1);
        const QJsonObject master = timeline("25", {m1, m2, s1}, {track("V1"), track("A1")}, "Master"), other = timeline("50", {clip("O", "V1", 0, 1, 0)}, {track("V1"), track("A1")}, "Other");
        const QString xml = write({deep, day, master, other}, "nested");
        QCOMPARE(xml.count("<project "), 2);
        QCOMPARE(xml.count("<media "), 2);
        const QJsonArray t = readBack(xml);
        QCOMPARE(t.size(), 4);
        QCOMPARE(t[1].toObject()["settings"].toObject()["fps"].toString(), QString("50"));
        QVERIFY(same(clips(t[0]), {m1, m2, s1}));
        const QString key = byName(clips(t[0]), "m1", "V1")["timelineRef"].toString();
        QCOMPARE(byName(clips(t[0]), "m2")["timelineRef"].toString(), key);
        for (const auto &x : t)
            if (x.toObject()["key"].toString() == key) {
                QVERIFY(x.toObject()["inner"].toBool());
                QCOMPARE(x.toObject()["name"].toString(), QString("Day & <Day>"));
                QCOMPARE(clips(x).size(), 3);
                QCOMPARE(byName(clips(x), "n")["clipKind"].toString(), QString("timeline"));
                return;
            }
        QFAIL("the inner timeline is not there");
    }

    static bool rect(const QJsonObject &c, double x, double y, double w, double h)
    {
        const QJsonArray fx = QJsonDocument::fromJson(c["effects"].toString().toUtf8()).array();
        const QJsonObject p = fx.isEmpty() ? QJsonObject() : fx[0].toObject()["params"].toObject();
        const bool ok = fx.size() == 1 && fx[0].toObject()["type"] == "transform" && qAbs(p["fposx"].toDouble() - x) < 0.02 && qAbs(p["fposy"].toDouble() - y) < 0.02
            && qAbs(p["fwidth"].toDouble() - w) < 0.02 && qAbs(p["fheight"].toDouble() - h) < 0.02;
        if (!ok) qWarning() << c["itemName"].toString() << c["effects"].toString();
        return ok;
    }
    void positionAndZoom()
    {
        // as DaVinci Resolve 21 writes Zoom 1.5, Position 200 / 50 and Zoom 0.5 on a 640 x 360 timeline
        const QByteArray res = "<format id=\"r0\" name=\"FFVideoFormatRateUndefined\" frameDuration=\"1/30s\" width=\"640\" height=\"360\"/>"
            "<format id=\"r4\" name=\"FFVideoFormat3840x2160p30\" frameDuration=\"1/30s\" width=\"3840\" height=\"2160\"/>"
            "<format id=\"r5\" frameDuration=\"1/30s\" width=\"400\" height=\"400\"/>"
            "<asset id=\"v\" start=\"0s\" duration=\"60s\" hasVideo=\"1\" format=\"r4\"><media-rep kind=\"original-media\" src=\"file:///m/v.mov\"/></asset>"
            "<asset id=\"q\" start=\"0s\" duration=\"60s\" hasVideo=\"1\" format=\"r5\"><media-rep kind=\"original-media\" src=\"file:///m/q.mov\"/></asset>";
        const auto item = [](const char *ref, const char *name, int at, const char *inside) {
            return QString("<asset-clip ref=\"%1\" name=\"%2\" offset=\"%3s\" start=\"0s\" duration=\"2s\">%4</asset-clip>").arg(ref, name).arg(at).arg(inside).toUtf8();
        };
        const QJsonObject r = FcpxmlFormat::read(doc(res,
            item("v", "In", 0, "<adjust-conform type=\"fit\"/><adjust-transform position=\"55.5556 13.8889\" scale=\"1.5 1.5\" anchor=\"0 0\"/>")
            + item("v", "Plain", 2, "<adjust-conform type=\"fit\"/><adjust-transform position=\"0 0\" scale=\"1 1\" anchor=\"0 0\"/>")
            + item("v", "Out", 4, "<adjust-conform type=\"fit\"/><adjust-transform position=\"0 0\" scale=\"0.5 0.5\" anchor=\"0 0\"/>")
            + item("q", "Fill", 6, "<adjust-conform type=\"fill\"/>") + item("q", "None", 8, "<adjust-conform type=\"none\"/>")
            + "<clip name=\"Held\" offset=\"10s\" start=\"0s\" duration=\"2s\"><adjust-transform scale=\"2 2\"/><video ref=\"v\" name=\"Held\" offset=\"0s\" duration=\"60s\"><adjust-conform type=\"fit\"/></video></clip>",
            "format=\"r0\""), "/x");
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonArray c = clips(r["timelines"].toArray()[0]);
        QCOMPARE(c.size(), 6);
        QVERIFY(rect(byName(c, "In"), 40, -140, 960, 540));
        QCOMPARE(byName(c, "Plain")["effects"].toString(), QString());
        QVERIFY(rect(byName(c, "Out"), 160, 90, 320, 180));
        QVERIFY(rect(byName(c, "Fill"), 0, -140, 640, 640));
        QVERIFY(rect(byName(c, "None"), 120, -20, 400, 400));
        QVERIFY(rect(byName(c, "Held"), -320, -180, 1280, 720));
        QCOMPARE(r["notes"].toArray().size(), 0);

        // ours there and back: a picture without its sound, one with it, a connected one
        const char *fx = "[{\"id\":\"f\",\"type\":\"transform\",\"enabled\":true,\"params\":{\"fposx\":-100.5,\"fposy\":33.25,\"fwidth\":1500,\"fheight\":700}}]";
        QJsonObject a = clip("A", "V1", 0, 2, 0), b = clip("B", "V1", 2, 2, 0), bs = clip("B", "A1", 2, 2, 0), d = clip("D", "V2", 1, 2, 0), k = clip("K", "V1", 4, 2, 0);
        bs["clipId"] = "Bs";
        link(b, bs);
        a["effects"] = b["effects"] = d["effects"] = fx;
        bs["effects"] = "[{\"type\":\"volume\",\"enabled\":true,\"params\":{\"volume\":0.5}}]";
        k["effects"] = "[{\"type\":\"transform\",\"enabled\":true,\"params\":{\"fposx\":{\"kf\":[]},\"fposy\":0,\"fwidth\":10,\"fheight\":10}}]";
        QStringList notes;
        const QJsonArray back = clips(readBack(write({timeline("25", {a, b, bs, d, k})}, "position_zoom", &notes))[0]);
        QCOMPARE(notes, QStringList{"Position / zoom keyframes are left out."});
        for (const char *n : {"A", "B", "D"}) QVERIFY(rect(byName(back, n, n[0] == 'D' ? "V2" : "V1"), -100.5, 33.25, 1500, 700));
        QVERIFY(byName(back, "B", "A1")["effects"].toString().contains("volume"));
        QCOMPARE(byName(back, "K")["effects"].toString(), QString());
    }

    void finalCutFiles()
    {
        // one hour of sequence timecode, media timecode, a connected title and music, a dissolve at the cut
        const QJsonObject r = FcpxmlFormat::read(doc(kAssets + "<effect id=\"t\" name=\"Basic Title\" uid=\"x\"/>",
            "<asset-clip ref=\"a\" offset=\"3600s\" name=\"One\" start=\"3610s\" duration=\"10s\">"
              "<adjust-volume amount=\"-6dB\"/>"
              "<title ref=\"t\" lane=\"1\" offset=\"3611s\" name=\"T\" duration=\"2s\"/>"
              "<asset-clip ref=\"s\" lane=\"-1\" offset=\"90305/25s\" name=\"Music\" start=\"4s\" duration=\"5s\"/><marker start=\"3612s\" value=\"m\"/></asset-clip>"
            "<transition name=\"Cross Dissolve\" offset=\"90240/25s\" duration=\"20/25s\"/>"
            "<asset-clip ref=\"a\" offset=\"3610s\" name=\"Two\" start=\"3650s\" duration=\"5s\" enabled=\"1\"/>",
            "format=\"r1\" tcStart=\"3600s\" duration=\"15s\""), "/x");
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonArray c = clips(r["timelines"].toArray()[0]);
        QCOMPARE(c.size(), 5);
        const QJsonObject one = byName(c, "One", "V1"), two = byName(c, "Two", "V1"), music = byName(c, "Music");
        QCOMPARE(one["itemPath"].toString(), QString("/m/a b.mov"));    // the original, not the proxy
        QCOMPARE(one["startTime"].toDouble(), 0.0);
        QCOMPARE(one["sourceOffset"].toDouble(), 10.0);
        QVERIFY(one["hasTransition"].toBool() && byName(c, "One", "A1")["hasTransition"].toBool());
        // the transition runs from 9.6 to 10.4 s, the cut is at 10
        QVERIFY(qAbs(one["durationSeconds"].toDouble() - 10.4) < 1e-6);
        QVERIFY(qAbs(two["startTime"].toDouble() - 9.6) < 1e-6);
        QVERIFY(qAbs(two["sourceOffset"].toDouble() - 49.6) < 1e-6);
        QVERIFY(qAbs(music["startTime"].toDouble() - 2.2) < 1e-6);      // 3612.2 in the clip that starts at 3610
        QCOMPARE(music["trackId"].toString(), QString("A2"));           // A1 is taken there
        QVERIFY(byName(c, "One", "A1")["effects"].toString().contains("volume"));
        QCOMPARE(one["effects"].toString(), QString());
        QVERIFY(QJsonDocument(r["notes"].toArray()).toJson().contains("Titles"));
    }

    void containersAndCuts()
    {
        // <clip> with a video element that carries its sound; a J cut; a clip that is off; no offsets at all
        const QJsonObject r = FcpxmlFormat::read(doc(kAssets,
            "<clip name=\"C\" offset=\"0s\" start=\"2s\" duration=\"4s\"><video ref=\"a\" offset=\"0s\" start=\"3600s\" duration=\"20s\">"
              "<audio ref=\"a\" lane=\"-1\" offset=\"3600s\" start=\"3600s\" duration=\"20s\"/></video></clip>"
            "<gap duration=\"2s\"/>"
            "<asset-clip ref=\"a\" name=\"J\" start=\"3605s\" duration=\"4s\" audioStart=\"3604s\" audioDuration=\"5s\"/>"
            "<asset-clip ref=\"a\" name=\"Off\" start=\"3605s\" duration=\"1s\" enabled=\"0\"/>"
            "<mc-clip name=\"MC\" ref=\"zz\" duration=\"1s\"/>"
            "<asset-clip ref=\"a\" name=\"L\" start=\"3605s\" duration=\"5s\" srcEnable=\"video\"/><transition duration=\"1s\"/>"
            "<asset-clip ref=\"a\" name=\"M\" start=\"3605s\" duration=\"5s\" srcEnable=\"video\"/>"), "/x");
        QVERIFY(r["ok"].toBool());
        const QJsonArray c = clips(r["timelines"].toArray()[0]);
        const QJsonObject v = byName(c, "C", "V1"), j = byName(c, "J", "V1"), ja = byName(c, "J", "A1"), l = byName(c, "L"), m = byName(c, "M");
        const QJsonObject in = byName(c, "a b.mov", "V1");
        QCOMPARE(v.isEmpty(), true);                                    // named by what is in it
        QCOMPARE(in["sourceOffset"].toDouble(), 2.0);
        QCOMPARE(in["durationSeconds"].toDouble(), 4.0);
        QCOMPARE(byName(c, "a b.mov", "A1")["sourceOffset"].toDouble(), 2.0);
        QCOMPARE(j["startTime"].toDouble(), 6.0);
        QCOMPARE(ja["startTime"].toDouble(), 5.0);
        QCOMPARE(ja["durationSeconds"].toDouble(), 5.0);
        QCOMPARE(ja["sourceOffset"].toDouble(), 4.0);
        QVERIFY(byName(c, "Off").isEmpty());
        QCOMPARE(l["startTime"].toDouble(), 12.0);
        QCOMPARE(m["startTime"].toDouble(), 16.0);                      // without offsets they lie over each other
        QVERIFY(l["hasTransition"].toBool());
        const QByteArray notes = QJsonDocument(r["notes"].toArray()).toJson();
        QVERIFY(notes.contains("switched off") && notes.contains("Multicam"));
    }

    void circlesAndLongFiles()
    {
        const QByteArray round = "<media id=\"m\" name=\"R\"><sequence format=\"r1\"><spine><ref-clip ref=\"m\" duration=\"1s\"/>"
                                 "<asset-clip ref=\"a\" offset=\"1s\" duration=\"1s\"/></spine></sequence></media>";
        const QJsonObject r = FcpxmlFormat::read(doc(kAssets + round, "<ref-clip ref=\"m\" name=\"R\" duration=\"2s\"/>"), "/x");
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["timelines"].toArray().size(), 2);
        QCOMPARE(clips(r["timelines"].toArray()[1]).size(), 2);          // only the media clip, picture and sound
        QByteArray deep;
        for (int i = 0; i < 5000; ++i) deep += "<gap duration=\"1s\">";
        QVERIFY(!FcpxmlFormat::read(doc("", deep), "/x")["ok"].toBool());
    }

    void refused()
    {
        const auto says = [](const QByteArray &x) { const QJsonObject r = FcpxmlFormat::read(x, "/x"); return r["ok"].toBool() ? QString("read") : r["error"].toString(); };
        const QByteArray good = write({timeline("25", {clip("A", "V1", 0, 1, 0)})}, "small").toUtf8();
        QCOMPARE(says(good), QString("read"));
        QVERIFY(says(good.left(good.size() / 2)).contains("damaged"));
        QVERIFY(says("").contains("damaged"));
        QVERIFY(says("{}").contains("damaged"));
        QVERIFY(says("<a/>").contains("not an FCPXML"));
        QVERIFY(says("<xmeml version=\"5\"/>").contains("Final Cut Pro 7"));
        QVERIFY(says("<fcpxml version=\"2.0\"/>").contains("version"));
        QVERIFY(says("<fcpxml version=\"1.9\"><resources/></fcpxml>").contains("no timeline"));
        QVERIFY(!FcpxmlFormat::write({}, {}, "p", 25)["ok"].toBool());
    }
};

QTEST_GUILESS_MAIN(TstFcpxml)
#include "tst_fcpxml.moc"
