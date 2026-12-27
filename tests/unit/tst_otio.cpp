// OtioFormat: our timelines -> .otio -> our timelines, files as other programs
// write them, and broken files. With GCS_OTIO_DUMP=<folder> the written files
// are left there (tests/render_equiv/otio_reference.py reads them with the
// reference library).
#include <QtTest>
#include <QJsonDocument>
#include <QTemporaryDir>
#include "core/OtioFormat.h"
#include "core/MediaTimecode.h"

static QJsonObject clip(const QString &id, const QString &track, double start, double dur, double src, const QString &path = "/m/a b#1.mov")
{
    const bool audio = track.startsWith('A');
    return {{"clipId", id}, {"trackId", track}, {"itemName", id}, {"itemPath", path}, {"startTime", start}, {"durationSeconds", dur},
            {"sourceOffset", src}, {"hasVideo", !audio}, {"hasAudio", audio}, {"hasTransition", false}, {"effects", ""},
            {"clipKind", ""}, {"titleParams", ""}, {"linkGroupId", ""}};
}
static QJsonObject track(const QString &id, bool off = false)
{
    return {{"trackId", id}, {"type", id.startsWith('A') ? "audio" : "video"}, {"name", ""}, {"disabled", off}, {"hidden", false},
            {"muted", false}, {"volume", id == "A1" ? 0.5 : 1.0}, {"solo", false}, {"pan", 0.0}, {"locked", false}};
}
static QJsonObject timeline(const QString &fps, const QJsonArray &clips)
{
    return {{"name", "Day 1"}, {"comment", "note"}, {"settings", QJsonObject{{"width", 1920}, {"height", 1080}, {"fps", fps}}},
            {"state", QJsonObject{{"tracks", QJsonArray{track("V2"), track("V1"), track("A1"), track("A2", true)}}, {"clips", clips}}}};
}
static QJsonObject parse(const QJsonObject &w) { return QJsonDocument::fromJson(w["json"].toString().toUtf8()).object(); }
static QJsonObject byName(const QJsonObject &state, const QString &name)
{
    for (const auto &c : state["clips"].toArray()) if (c.toObject()["itemName"].toString() == name) return c.toObject();
    return {};
}
static void dump(const QJsonObject &w, const char *name)
{
    const QString d = qEnvironmentVariable("GCS_OTIO_DUMP");
    if (d.isEmpty()) return;
    QFile f(d + "/" + name);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(w["json"].toString().toUtf8());
}

class TstOtio : public QObject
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
        // V1: a gap of 10, A 100 frames, B from 90 on (overlap 20, cut 8 into it), C touching; V2: one later clip
        QJsonObject a = clip("A", "V1", 10 * f, 100 * f, 30 * f), b = clip("B", "V1", 90 * f, 60 * f, 50 * f), c = clip("C", "V1", 150 * f, 5 * f, 0);
        a["hasTransition"] = true; a["transitionDuration"] = 20 * f; a["transitionCutOffset"] = 8 * f;
        a["transitionType"] = "bar-wipe-lr"; a["transitionOriginalBId"] = "B"; a["transitionBorder"] = 40;
        a["effects"] = "[{\"type\":\"grade\",\"nodes\":[]}]";
        QJsonObject v = clip("V", "V2", 200 * f, 40 * f, 7 * f), s = clip("S", "A1", 200 * f, 40 * f, 7 * f);
        v["linkGroupId"] = "g1"; s["linkGroupId"] = "g1";
        const QJsonObject w = OtioFormat::write({timeline(fps, {c, a, s, b, v})}, {{"/m/a b#1.mov", QJsonObject{{"duration", 1000 * f}}}}, "p", 30);
        QVERIFY2(w["ok"].toBool(), qPrintable(w["error"].toString()));
        dump(w, qPrintable("rt_" + fps + ".otio"));
        const QJsonObject t0 = parse(w);
        const QJsonArray tr = t0["tracks"].toObject()["children"].toArray();
        QCOMPARE(tr.size(), 4);
        QCOMPARE(tr[0].toObject()["name"].toString(), QString("V1"));       // bottom first
        QCOMPARE(tr[3].toObject()["enabled"].toBool(), false);
        const QJsonArray k = tr[0].toObject()["children"].toArray();        // gap, A, wipe, B, C
        QCOMPARE(k.size(), 5);
        QCOMPARE(k[1].toObject()["media_references"].toObject()["DEFAULT_MEDIA"].toObject()["target_url"].toString(), QString("/m/a b#1.mov"));
        QCOMPARE(k[1].toObject()["source_range"].toObject()["duration"].toObject()["value"].toDouble(), 88.0);
        QCOMPARE(k[2].toObject()["in_offset"].toObject()["value"].toDouble(), 8.0);
        QCOMPARE(k[2].toObject()["out_offset"].toObject()["value"].toDouble(), 12.0);
        QCOMPARE(k[3].toObject()["source_range"].toObject()["start_time"].toObject()["value"].toDouble(), 58.0);

        const QJsonObject r = OtioFormat::read(w["json"].toString().toUtf8(), "/x");
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonObject t = r["timelines"].toArray()[0].toObject(), st = t["state"].toObject();
        QCOMPARE(t["name"].toString(), QString("Day 1"));
        QCOMPARE(t["settings"].toObject()["fps"].toString(), fps);
        QCOMPARE(st["tracks"].toArray()[2].toObject()["volume"].toDouble(), 0.5);
        QCOMPARE(st["clips"].toArray().size(), 5);
        QCOMPARE(r["media"].toArray(), QJsonArray{"/m/a b#1.mov"});
        for (const QJsonObject &o : {a, b, c, v, s}) {
            const QJsonObject n = byName(st, o["itemName"].toString());
            for (const char *key : {"startTime", "durationSeconds", "sourceOffset"})
                QVERIFY2(qAbs(n[key].toDouble() - o[key].toDouble()) < 1e-6, qPrintable(o["itemName"].toString() + " " + key));
            for (const char *key : {"trackId", "itemPath", "effects", "hasVideo", "hasAudio", "hasTransition"})
                QCOMPARE(n[key], o[key]);
        }
        const QJsonObject na = byName(st, "A");
        QCOMPARE(na["transitionType"].toString(), QString("bar-wipe-lr"));
        QCOMPARE(na["transitionBorder"].toInt(), 40);
        QVERIFY(qAbs(na["transitionCutOffset"].toDouble() - 8 * f) < 1e-6);
        QCOMPARE(na["transitionOriginalBId"], byName(st, "B")["clipId"]);
        QCOMPARE(byName(st, "V")["linkedClipId"], byName(st, "S")["clipId"]);
        QVERIFY(byName(st, "S")["isLinked"].toBool());
    }
    void clipSpeed()
    {
        // A at 200% dissolves into B at 50%; the cut is 8 frames into the overlap
        const double f = 0.04;
        QJsonObject a = clip("A", "V1", 0, 100 * f, 30 * f), b = clip("B", "V1", 80 * f, 60 * f, 50 * f);
        a["speed"] = 2; b["speed"] = 0.5;
        a["hasTransition"] = true; a["transitionDuration"] = 20 * f; a["transitionCutOffset"] = 8 * f;
        a["transitionType"] = "crossfade"; a["transitionOriginalBId"] = "B";
        const QJsonObject w = OtioFormat::write({timeline("25", {a, b})}, {{"/m/a b#1.mov", QJsonObject{{"duration", 400 * f}}}}, "p", 30);
        QVERIFY2(w["ok"].toBool(), qPrintable(w["error"].toString()));
        dump(w, "speed.otio");
        const QJsonArray k = parse(w)["tracks"].toObject()["children"].toArray()[0].toObject()["children"].toArray();
        QCOMPARE(k[0].toObject()["effects"].toArray()[0].toObject()["time_scalar"].toDouble(), 2.0);
        QCOMPARE(k[2].toObject()["source_range"].toObject()["start_time"].toObject()["value"].toDouble(), 54.0);   // 8 frames at 50%
        const auto check = [&](const QByteArray &json) {
            const QJsonObject st = OtioFormat::read(json, "/x")["timelines"].toArray()[0].toObject()["state"].toObject();
            for (const QJsonObject &o : {a, b}) {
                const QJsonObject n = byName(st, o["itemName"].toString());
                for (const char *key : {"startTime", "durationSeconds", "sourceOffset", "speed"})
                    QVERIFY2(qAbs(n[key].toDouble() - o[key].toDouble()) < 1e-6, qPrintable(o["itemName"].toString() + " " + key));
            }
        };
        const QByteArray json = w["json"].toString().toUtf8();
        check(json);
        check(QByteArray(json).replace("gpu-cine-studio", "another"));          // without what only we know
        QJsonObject r = OtioFormat::read(QByteArray(json).replace("\"time_scalar\": 2", "\"time_scalar\": -1").replace("\"time_scalar\":2", "\"time_scalar\":-1"), "/x");
        QVERIFY(QJsonDocument(r["notes"].toArray()).toJson().contains("normal speed"));
    }
    void mediaUrls()
    {
        for (const char *url : {"file:///m/a%20%C3%A9.mov", "file://localhost/m/a%20%C3%A9.mov", "/m/a \xc3\xa9.mov"}) {
            const QJsonObject w = OtioFormat::write({timeline("25", {clip("A", "V1", 0, 1, 0)})}, {}, "p", 25);
            const QString text = w["json"].toString().replace("/m/a b#1.mov", QString::fromUtf8(url));
            QCOMPARE(OtioFormat::read(text.toUtf8(), "/x")["media"].toArray(), QJsonArray{QString::fromUtf8("/m/a \xc3\xa9.mov")});
        }
        QJsonObject s = clip("x.mov (Audio)", "A1", 0, 1, 0);
        const QJsonObject w = OtioFormat::write({timeline("25", {s})}, {}, "p", 25);
        QVERIFY(w["json"].toString().contains("\"name\": \"x.mov\""));
        QCOMPARE(byName(OtioFormat::read(w["json"].toString().toUtf8(), "/x")["timelines"].toArray()[0].toObject()["state"].toObject(),
                        "x.mov (Audio)")["trackId"].toString(), QString("A1"));
    }
    void severalTimelines()
    {
        const QJsonObject w = OtioFormat::write({timeline("25", {clip("A", "V1", 0, 1, 0)}), timeline("auto", {})}, {}, "p", 50);
        dump(w, "two.otio");
        QCOMPARE(parse(w)["OTIO_SCHEMA"].toString(), QString("SerializableCollection.1"));
        const QJsonArray t = OtioFormat::read(w["json"].toString().toUtf8(), "/x")["timelines"].toArray();
        QCOMPARE(t.size(), 2);
        QCOMPARE(t[1].toObject()["state"].toObject()["clips"].toArray().size(), 0);
    }
    void timelineInTimeline()
    {
        // Day (picture + sound) twice in Master, the second a part of it, dissolve between; Day itself has a Title timeline in it
        const auto named = [](QJsonObject t, const char *id, bool inner) { t["id"] = id; t["name"] = id; t["inner"] = inner; return t; };
        const auto nest = [](const char *id, const char *tr, double at, double dur, double src, const char *ref, const char *group) {
            QJsonObject c = clip(id, tr, at, dur, src, "");
            c["clipKind"] = "timeline"; c["timelineRef"] = ref; c["linkGroupId"] = group; return c; };
        const QJsonObject title = named(timeline("25", {clip("T", "V1", 0, 2, 0)}), "Title", true);
        const QJsonObject day = named(timeline("25", {clip("A", "V1", 0, 6, 1), nest("t", "V2", 1, 2, 0, "Title", "")}), "Day", true);
        QJsonObject m1 = nest("m1", "V1", 0, 6, 0, "Day", "g1");
        m1["hasTransition"] = true; m1["transitionDuration"] = 2; m1["transitionCutOffset"] = 1; m1["transitionOriginalBId"] = "m2";
        m1["transitionType"] = "crossfade";
        const QJsonObject master = named(timeline("25", {m1, nest("s1", "A1", 0, 6, 0, "Day", "g1"), nest("m2", "V1", 4, 3, 2, "Day", "")}), "Master", false);
        const QJsonObject w = OtioFormat::write({title, day, master}, {}, "p", 25);
        QVERIFY2(w["ok"].toBool(), qPrintable(w["error"].toString()));
        dump(w, "nested.otio");
        const QJsonObject file = parse(w);
        QCOMPARE(file["OTIO_SCHEMA"].toString(), QString("Timeline.1"));        // the inner ones are not beside it
        const QJsonObject first = file["tracks"].toObject()["children"].toArray()[0].toObject()["children"].toArray()[0].toObject();
        QCOMPARE(first["OTIO_SCHEMA"].toString(), QString("Stack.1"));
        QCOMPARE(first["name"].toString(), QString("Day"));
        QCOMPARE(first["source_range"].toObject()["duration"].toObject()["value"].toDouble(), 125.0);     // up to the cut
        QVERIFY(!first.contains("media_references"));

        QString bare = w["json"].toString();
        for (const bool ours : {true, false}) {
            if (!ours) bare.replace("\"gpu-cine-studio\"", "\"other\"");
            const QJsonObject r = OtioFormat::read(bare.toUtf8(), "/x");
            QVERIFY(r["ok"].toBool());
            const QJsonArray t = r["timelines"].toArray();
            QCOMPARE(t.size(), 3);                                               // each once
            QHash<QString, QJsonObject> by;
            for (const auto &x : t) by[x.toObject()["name"].toString()] = x.toObject();
            QCOMPARE(by["Master"]["inner"].toBool(), false);
            QCOMPARE(by["Day"]["inner"].toBool(), true);
            QCOMPARE(by["Day"]["settings"].toObject()["fps"], by["Master"]["settings"].toObject()["fps"]);
            const QJsonObject st = by["Master"]["state"].toObject();
            QCOMPARE(st["clips"].toArray().size(), 3);
            int pictures = 0, linked = 0;
            for (const auto &x : st["clips"].toArray()) {
                const QJsonObject c = x.toObject();
                QCOMPARE(c["clipKind"].toString(), QString("timeline"));
                QCOMPARE(c["timelineRef"], by["Day"]["key"]);
                QCOMPARE(c["nestedLength"].toDouble(), 6.0);
                linked += c["isLinked"].toBool();
                if (c["trackId"].toString() != "V1") continue;
                ++pictures;
                const QJsonObject o = c["hasTransition"].toBool() ? m1 : nest("m2", "V1", 4, 3, 2, "Day", "");
                for (const char *key : {"startTime", "durationSeconds", "sourceOffset", "transitionDuration"})
                    QVERIFY2(qAbs(c[key].toDouble() - o[key].toDouble()) < 1e-6, key);
            }
            QCOMPARE(pictures, 2);
            if (ours) QCOMPARE(linked, 2);
            for (const auto &x : by["Day"]["state"].toObject()["clips"].toArray())
                if (x.toObject()["clipKind"].toString() == "timeline") QCOMPARE(x.toObject()["timelineRef"], by["Title"]["key"]);
        }
        // both chosen: the one used is the one beside it
        const QJsonObject w2 = OtioFormat::write({title, named(day, "Day", false), master}, {}, "p", 25);
        const QJsonArray t2 = OtioFormat::read(w2["json"].toString().toUtf8(), "/x")["timelines"].toArray();
        QCOMPARE(t2.size(), 3);
        QCOMPARE(t2[1].toObject()["state"].toObject()["clips"].toArray()[0].toObject()["timelineRef"], t2[0].toObject()["key"]);
        QCOMPARE(t2[2].toObject()["name"].toString(), QString("Title"));
        // a circle: refused on the way out, the place left empty on the way in
        const QJsonObject x = named(timeline("25", {nest("x", "V1", 0, 1, 0, "Y", "")}), "X", false);
        const QJsonObject y = named(timeline("25", {nest("y", "V1", 0, 1, 0, "X", "")}), "Y", false);
        QVERIFY(!OtioFormat::write({x, y}, {}, "p", 25)["ok"].toBool());
        QVERIFY(!OtioFormat::write({x}, {}, "p", 25)["ok"].toBool());
        QString loop = OtioFormat::write({title, day, master}, {}, "p", 25)["json"].toString();
        loop.replace("\"id\": \"Title\"", "\"id\": \"Master\"");
        const QJsonObject c = OtioFormat::read(loop.toUtf8(), "/x");
        QVERIFY(c["ok"].toBool());
        QVERIFY(QJsonDocument(c["notes"].toArray()).toJson().contains("contained itself"));
    }
    void foreignFile()
    {
        // Clip.1, media starting at an hour, a relative path, a dissolve longer than the spare media, picture + sound to link
        const auto rt = [](double v) { return QJsonObject{{"OTIO_SCHEMA", "RationalTime.1"}, {"value", v}, {"rate", 25}}; };
        const auto rg = [&](double s, double d) { return QJsonObject{{"OTIO_SCHEMA", "TimeRange.1"}, {"start_time", rt(s)}, {"duration", rt(d)}}; };
        const auto cl = [&](const char *n, double s, double d) {
            return QJsonObject{{"OTIO_SCHEMA", "Clip.1"}, {"name", n}, {"source_range", rg(s, d)},
                {"media_reference", QJsonObject{{"OTIO_SCHEMA", "ExternalReference.1"}, {"target_url", "sub%20dir/x.mov"}, {"available_range", rg(90000, 200)}}}}; };
        const QJsonObject dis{{"OTIO_SCHEMA", "Transition.1"}, {"transition_type", "SMPTE_Dissolve"}, {"in_offset", rt(10)}, {"out_offset", rt(10)}};
        const QJsonObject gap{{"OTIO_SCHEMA", "Gap.1"}, {"source_range", rg(0, 5)}};
        const auto tr = [](const char *kind, const QJsonArray &c) { return QJsonObject{{"OTIO_SCHEMA", "Track.1"}, {"kind", kind}, {"children", c}}; };
        const QJsonArray kids{cl("one", 90100, 97), dis, cl("two", 90004, 50), gap, dis, cl("three", 90020, 30)};
        const QJsonObject file{{"OTIO_SCHEMA", "Timeline.1"}, {"name", "f"}, {"tracks", QJsonObject{{"OTIO_SCHEMA", "Stack.1"},
            {"children", QJsonArray{tr("Video", kids), tr("Audio", {gap, gap, cl("snd", 90000, 10)}), tr("Audio", kids)}}}}};
        const QJsonObject r = OtioFormat::read(QJsonDocument(file).toJson(), "/base");
        QVERIFY(r["ok"].toBool());
        QCOMPARE(r["media"].toArray(), QJsonArray{"/base/sub dir/x.mov"});
        const QJsonObject st = r["timelines"].toArray()[0].toObject()["state"].toObject();
        QCOMPARE(st["clips"].toArray().size(), 7);
        const QJsonObject one = byName(st, "one"), two = byName(st, "two"), three = byName(st, "three");
        QCOMPARE(one["sourceOffset"].toDouble(), 4.0);
        QVERIFY(qAbs(one["durationSeconds"].toDouble() - 100 / 25.0) < 1e-9);     // only 3 frames left in the media
        QVERIFY(qAbs(two["startTime"].toDouble() - (97 - 4) / 25.0) < 1e-9);      // only 4 before
        QCOMPARE(two["sourceOffset"].toDouble(), 0.0);
        QVERIFY(qAbs(one["transitionDuration"].toDouble() - 7 / 25.0) < 1e-9);
        QVERIFY(qAbs(three["startTime"].toDouble() - 152 / 25.0) < 1e-9);
        QVERIFY(one["isLinked"].toBool() && two["isLinked"].toBool() && three["isLinked"].toBool());
        QVERIFY(!byName(st, "snd")["isLinked"].toBool());
        QVERIFY(!r["notes"].toArray().isEmpty());
    }
    void broken()
    {
        for (const char *s : {"", "[]", "{", "{\"OTIO_SCHEMA\":\"Clip.2\"}", "{\"a\":1}"})
            QVERIFY(!OtioFormat::read(s, "/")["ok"].toBool());
        QVERIFY(OtioFormat::read("{\"OTIO_SCHEMA\":\"Timeline.1\",\"tracks\":null}", "/")["ok"].toBool());
        QVERIFY(!OtioFormat::write({}, {}, "", 25)["ok"].toBool());
        QVERIFY(!OtioFormat::write({timeline("25", {clip("A", "V1", 0, 1, 0), clip("B", "V1", 0, 1, 0)})}, {}, "", 25).isEmpty());
    }
    void mediaTimecode()
    {
        const QString file = qEnvironmentVariable("GCS_TC_FILE");
        if (file.isEmpty()) QSKIP("GCS_TC_FILE is not set");
        const MediaTimecode::Start t = MediaTimecode::read(file);
        QVERIFY(t.valid);
        QCOMPARE(t.frames, qint64(90250));      // 01:00:10:00 at 25
        QCOMPARE(t.rate, 25.0);
        const QJsonObject w = OtioFormat::write({timeline("25", {clip("A", "V1", 0, 1, 1, file)})}, {}, "", 25);
        const QJsonObject c = parse(w)["tracks"].toObject()["children"].toArray()[0].toObject()["children"].toArray()[0].toObject();
        QCOMPARE(c["source_range"].toObject()["start_time"].toObject()["value"].toDouble(), 90275.0);
        const QJsonObject r = OtioFormat::read(w["json"].toString().toUtf8(), "/");
        QCOMPARE(byName(r["timelines"].toArray()[0].toObject()["state"].toObject(), "A")["sourceOffset"].toDouble(), 1.0);
    }
};
QTEST_GUILESS_MAIN(TstOtio)
#include "tst_otio.moc"
