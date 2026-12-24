// TimelineFile: our timelines -> .gpucst -> another project (new ids, bin
// folders, moved files, embedded files), import from a .gpucs, and files that
// must be refused.
#include <QtTest>
#include <QJsonDocument>
#include <QTemporaryDir>
#include "core/TimelineFile.h"

static QJsonObject clip(const QString &id, const QString &track, double start, double dur, const QString &path, const QString &source)
{
    const bool audio = track.startsWith('A');
    return {{"clipId", id}, {"trackId", track}, {"itemName", id}, {"itemPath", path}, {"startTime", start}, {"durationSeconds", dur},
            {"sourceOffset", 0.5}, {"hasVideo", !audio}, {"hasAudio", audio}, {"hasTransition", false}, {"effects", ""}, {"clipKind", ""},
            {"titleParams", ""}, {"linkGroupId", ""}, {"linkedClipId", ""}, {"isLinked", false}, {"sourceItemId", source},
            {"waveformPath", "/old/.cache/w.bin"}, {"transitionOriginalBId", ""}};
}
static QJsonObject timeline(const QString &id, const QString &name, const QJsonArray &clips)
{
    const auto track = [](const char *t, const char *type) { return QJsonObject{{"trackId", t}, {"type", type}, {"name", "x"}, {"volume", 0.5}}; };
    return {{"id", id}, {"name", name}, {"comment", "note"},
            {"settings", QJsonObject{{"width", 1920}, {"height", 1080}, {"fps", "25"}, {"fit", QJsonObject{{"scaling", "fill"}}}}},
            {"state", QJsonObject{{"tracks", QJsonArray{track("V2", "video"), track("V1", "video"), track("A1", "audio")}},
                                  {"clips", clips}, {"masterVolume", 0.8}}}};
}
static QJsonObject nested(const QString &id, const QString &ref)
{
    QJsonObject c = clip(id, "V1", 0, 2, "", "");
    c["clipKind"] = "timeline"; c["timelineRef"] = ref; c["nestedLength"] = 2;
    return c;
}
static QJsonObject source(const QString &id, const QString &path, const QString &size, const QString &duration = "00:00:10.00")
{
    return {{"id", id}, {"type", "video"}, {"name", "My " + QFileInfo(path).fileName()}, {"path", path}, {"duration", duration},
            {"source", QJsonObject{{"size", size}, {"mtime", "1"}}}, {"metadata", QJsonObject{{"duration", duration}, {"resolution", "640x360"}}}};
}
static QJsonObject folder(const QString &name, const QJsonArray &children)
{
    return {{"id", "f_" + name}, {"type", "folder"}, {"name", name}, {"children", children}};
}
static QByteArray bytes(const QJsonObject &o) { return QJsonDocument(o).toJson(); }
static QByteArray jsonOf(const QJsonObject &w) { return w["json"].toString().toUtf8(); }
static void put(const QString &path, const QByteArray &data)
{
    QVERIFY(QDir().mkpath(QFileInfo(path).path()));
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write(data) == data.size());
}
static QJsonArray clips(const QJsonObject &t) { return t["state"].toObject()["clips"].toArray(); }
static QJsonObject byName(const QJsonArray &list, const QString &name, const char *key = "itemName")
{
    for (const auto &c : list) if (c.toObject()[key].toString() == name) return c.toObject();
    return {};
}

class TstTimelineFile : public QObject
{
    Q_OBJECT
    QTemporaryDir tmp;
    QString a, b;                 // the two projects' folders
    QJsonObject project;          // the first one
    QString lut = "{\"lut-file\":\"%1\",\"intensity\":1}";

private slots:
    void init()
    {
        QDir(tmp.path()).removeRecursively();
        a = tmp.path() + "/projA"; b = tmp.path() + "/projB";
        put(a + "/media/one.mp4", "11111");
        put(a + "/media/two.mp4", "2222");
        put(a + "/luts/look.cube", "LUT");
        QVERIFY(QDir().mkpath(b));
        // Deep in Inner in Main; Other uses what the export must not take
        QJsonObject c1 = clip("c1", "V1", 0, 4, "file://" + a + "/media/one.mp4", "i1"), c2 = clip("c2", "V1", 3, 4, a + "/media/two.mp4", "i2"),
                    v = clip("v", "V2", 8, 2, a + "/media/one.mp4", "i1"), s = clip("s", "A1", 8, 2, a + "/media/one.mp4", "i1"),
                    t = clip("t", "V2", 0, 1, "", "title1");
        c1["hasTransition"] = true; c1["transitionOriginalBId"] = "c2"; c1["transitionType"] = "bar-wipe-lr";
        for (auto *x : {&v, &s}) { (*x)["linkGroupId"] = "g1"; (*x)["isLinked"] = true; }
        v["linkedClipId"] = "s"; s["linkedClipId"] = "v";
        t["clipKind"] = "title"; t["titleParams"] = "{\"text\":\"Hi\"}";
        c2["effects"] = "[{\"id\":\"e1\",\"type\":\"grade\",\"nodes\":[{\"id\":\"n1\",\"params\":" + lut.arg("luts/look.cube")
                        + "}],\"keyLinks\":[{\"from\":\"n1\"}]}]";
        project = {{"name", "Day 1"}, {"dir", a},
                   {"timelines", QJsonArray{timeline("tl1", "Main", {c1, c2, v, s, t, nested("n1", "tl3")}),
                                            timeline("tl2", "Other", {clip("o", "V1", 0, 1, a + "/media/unused.mp4", "i3")}),
                                            timeline("tl3", "Inner", {nested("n2", "tl4")}),
                                            timeline("tl4", "Deep", {clip("d", "V1", 0, 2, a + "/media/two.mp4", "i2")})}},
                   {"bin", QJsonArray{folder("Cam", {folder("A", {source("i1", a + "/media/one.mp4", "5")}), source("i3", a + "/media/unused.mp4", "9")}),
                                      source("i2", a + "/media/two.mp4", "4"),
                                      QJsonObject{{"id", "title1"}, {"type", "title"}, {"name", "Hi"}, {"titleParams", "{\"text\":\"Hi\"}"}, {"duration", "00:00:05.00"}},
                                      QJsonObject{{"id", "title2"}, {"type", "title"}, {"name", "Unused"}, {"titleParams", "{}"}}}}};
    }

    void contents()
    {
        const QJsonObject w = TimelineFile::write(project, {"tl1"}, false);
        QVERIFY2(w["ok"].toBool(), qPrintable(w["error"].toString()));
        const QJsonObject f = QJsonDocument::fromJson(jsonOf(w)).object();
        const QJsonArray t = f["timelines"].toArray();
        QCOMPARE(t.size(), 3);                                    // Main, Inner, Deep; not Other
        QCOMPARE(t[0].toObject()["inner"].toBool(), false);
        QCOMPARE(t[2].toObject()["name"].toString(), QString("Deep"));
        QVERIFY(t[2].toObject()["inner"].toBool());
        const QByteArray text = jsonOf(w);
        for (const char *not_in : {"unused.mp4", "title2", ".cache", "Other"}) QVERIFY2(!text.contains(not_in), not_in);
        const QJsonArray bin = f["bin"].toArray();
        const QJsonObject one = bin[0].toObject()["children"].toArray()[0].toObject()["children"].toArray()[0].toObject();
        QCOMPARE(one["relativePath"].toString(), QString("media/one.mp4"));
        QCOMPARE(one["fileSize"].toString(), QString("5"));
        QCOMPARE(one["metadata"].toObject()["resolution"].toString(), QString("640x360"));
        QCOMPARE(f["files"].toArray()[0].toObject()["relativePath"].toString(), QString("luts/look.cube"));
        QVERIFY(!f["files"].toArray()[0].toObject().contains("data"));
        QCOMPARE(w["notes"].toArray().size(), 1);                 // the LUT is only named
        QVERIFY(!TimelineFile::write(project, {"nope"}, false)["ok"].toBool());
    }

    void intoAnotherProject()
    {
        const QJsonObject r = TimelineFile::read(jsonOf(TimelineFile::write(project, {"tl1"}, false)), tmp.path(), b);
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        // the other project has two.mp4 (as a URL), a folder "Cam" and a timeline "Main"
        const QJsonObject target{{"dir", b}, {"names", QJsonArray{"Main", "Main (Day 1)"}}, {"nextId", 7},
                                 {"bin", QJsonArray{folder("Cam", {}), source("mine", "file://" + a + "/media/two.mp4", "4")}}};
        const QJsonObject p = TimelineFile::plan(r, {"tl1"}, target);
        QVERIFY2(p["ok"].toBool(), qPrintable(p["error"].toString()));
        const QJsonArray t = p["timelines"].toArray();
        QCOMPARE(t.size(), 3);
        const QJsonObject main = byName(t, "Main (Day 1) 2", "name"), inner = byName(t, "Inner", "name"), deep = byName(t, "Deep", "name");
        QCOMPARE(main["id"].toString(), QString("tl7"));
        QCOMPARE(p["nextId"].toInt(), 10);
        QCOMPARE(main["inner"].toBool(), false);
        QVERIFY(inner["inner"].toBool());
        // timelines inside
        QCOMPARE(byName(clips(main), "n1")["timelineRef"], inner["id"]);
        QCOMPARE(byName(clips(inner), "n2")["timelineRef"], deep["id"]);
        // bin: the folder that exists is used, the other is new; two.mp4 is not added again
        const QJsonArray add = p["bin"].toArray();
        QCOMPARE(add.size(), 3);
        QCOMPARE(add[0].toObject()["parent"].toString(), QString("f_Cam"));
        QCOMPARE(add[0].toObject()["item"].toObject()["name"].toString(), QString("A"));
        QCOMPARE(add[1].toObject()["parent"], add[0].toObject()["item"].toObject()["id"]);
        const QJsonObject one = add[1].toObject()["item"].toObject();
        QCOMPARE(one["name"].toString(), QString("My one.mp4"));
        QCOMPARE(one["metadata"].toObject()["resolution"].toString(), QString("640x360"));
        QCOMPARE(add[2].toObject()["item"].toObject()["type"].toString(), QString("title"));
        // clips: every id is new, every reference points at the new one
        const QJsonArray cs = clips(main);
        QSet<QString> ids;
        for (const auto &c : cs) { ids.insert(c.toObject()["clipId"].toString()); QCOMPARE(c.toObject()["waveformPath"].toString(), QString()); }
        QCOMPARE(ids.size(), 6);
        for (const char *old : {"c1", "c2", "v", "s", "t", "n1"}) QVERIFY(!ids.contains(old));
        const QJsonObject c1 = byName(cs, "c1"), c2 = byName(cs, "c2"), v = byName(cs, "v"), s = byName(cs, "s");
        QCOMPARE(c1["transitionOriginalBId"], c2["clipId"]);
        QCOMPARE(v["linkedClipId"], s["clipId"]);
        QCOMPARE(s["linkedClipId"], v["clipId"]);
        QCOMPARE(v["linkGroupId"], s["linkGroupId"]);
        QVERIFY(v["linkGroupId"].toString() != "g1" && !v["linkGroupId"].toString().isEmpty());
        QCOMPARE(c1["sourceItemId"], one["id"]);
        QCOMPARE(c2["sourceItemId"].toString(), QString("mine"));
        QCOMPARE(byName(cs, "t")["sourceItemId"], add[2].toObject()["item"].toObject()["id"]);
        QVERIFY(c2["effects"].toString().contains(a + "/luts/look.cube"));     // the relative name is of the other project
        QVERIFY(c2["effects"].toString().contains("keyLinks"));
        // the rest is the same
        QCOMPARE(main["settings"], project["timelines"].toArray()[0].toObject()["settings"]);
        QCOMPARE(main["comment"].toString(), QString("note"));
        QCOMPARE(main["state"].toObject()["tracks"], project["timelines"].toArray()[0].toObject()["state"].toObject()["tracks"]);
        QCOMPARE(main["state"].toObject()["masterVolume"].toDouble(), 0.8);
        for (const char *key : {"startTime", "durationSeconds", "sourceOffset", "trackId", "itemPath", "transitionType", "titleParams"})
            for (const auto &o : clips(project["timelines"].toArray()[0].toObject()))
                QCOMPARE(byName(cs, o.toObject()["itemName"].toString())[key], o.toObject()[key]);
        // a second import: the sources are there, ids are new again
        const QJsonObject p2 = TimelineFile::plan(r, {"tl4"}, target);
        QCOMPARE(p2["timelines"].toArray().size(), 1);
        QCOMPARE(p2["bin"].toArray().size(), 0);
        QVERIFY(clips(p2["timelines"].toArray()[0].toObject())[0].toObject()["clipId"] != clips(deep)[0].toObject()["clipId"]);
    }

    void movedFiles()
    {
        const QByteArray json = jsonOf(TimelineFile::write(project, {"tl1"}, false));
        // the whole folder is elsewhere now, the file with it
        QVERIFY(QDir().rename(a, tmp.path() + "/moved"));
        const QString m = tmp.path() + "/moved";
        const QJsonObject r = TimelineFile::read(json, m, b);
        QCOMPARE(r["notes"].toArray().size(), 0);
        for (const auto &x : r["media"].toArray()) QVERIFY2(QFile::exists(x.toString()), qPrintable(x.toString()));
        QCOMPARE(byName(clips(r["timelines"].toArray()[0].toObject()), "c1")["itemPath"].toString(), m + "/media/one.mp4");
        QCOMPARE(r["files"].toArray()[0].toObject()["found"].toString(), m + "/luts/look.cube");
        // another file of that name is not taken
        put(m + "/media/one.mp4", "something else");
        QCOMPARE(byName(clips(TimelineFile::read(json, m, b)["timelines"].toArray()[0].toObject()), "c1")["itemPath"].toString(), "file://" + a + "/media/one.mp4");
        // nowhere: the project's own copy (same name, size and length) is used
        put(b + "/copy/one.mp4", "11111");
        const QJsonObject lost = TimelineFile::read(json, tmp.path() + "/nowhere", b);
        const QJsonObject p = TimelineFile::plan(lost, {"tl1"}, {{"dir", b}, {"nextId", 1}, {"bin", QJsonArray{source("mine", b + "/copy/one.mp4", "5")}}});
        const QJsonObject c1 = byName(clips(p["timelines"].toArray()[0].toObject()), "c1"), c2 = byName(clips(p["timelines"].toArray()[0].toObject()), "c2");
        QCOMPARE(c1["sourceItemId"].toString(), QString("mine"));
        QCOMPARE(c1["itemPath"].toString(), b + "/copy/one.mp4");
        QCOMPARE(c2["itemPath"].toString(), a + "/media/two.mp4");             // missing: left for the relink
        QVERIFY(!c2["sourceItemId"].toString().isEmpty());
        QCOMPARE(p["notes"].toArray().size(), 2);                              // that, and the LUT
        // not when its length is another one
        const QJsonObject p2 = TimelineFile::plan(lost, {"tl1"}, {{"dir", b}, {"nextId", 1}, {"bin", QJsonArray{source("mine", b + "/copy/one.mp4", "5", "00:00:11.00")}}});
        QVERIFY(byName(clips(p2["timelines"].toArray()[0].toObject()), "c1")["sourceItemId"].toString() != "mine");
    }

    void embedded()
    {
        const QJsonObject w = TimelineFile::write(project, {"tl1"}, true);
        QCOMPARE(w["embedded"].toInt(), 1);
        QVERIFY(QDir(a).removeRecursively());
        put(b + "/Imported files/look.cube", "mine");             // another LUT of that name
        const QJsonObject target{{"dir", b}, {"nextId", 1}};
        const QJsonObject r = TimelineFile::read(jsonOf(w), tmp.path(), b);
        QCOMPARE(QDir(b + "/Imported files").entryList(QDir::Files).size(), 1);     // reading writes nothing
        for (int i = 0; i < 2; ++i) {                             // the second time the one written is found
            const QJsonObject p = TimelineFile::plan(r, {"tl1"}, target);
            QVERIFY2(p["ok"].toBool(), qPrintable(p["error"].toString()));
            QVERIFY(byName(clips(p["timelines"].toArray()[0].toObject()), "c2")["effects"].toString().contains(b + "/Imported files/look 2.cube"));
        }
        QCOMPARE(QDir(b + "/Imported files").entryList(QDir::Files), QStringList({"look 2.cube", "look.cube"}));
        QFile f(b + "/Imported files/look 2.cube");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("LUT"));
        // a name cannot lead out of the folder, and only LUTs and images are written
        QJsonObject bad = QJsonDocument::fromJson(jsonOf(w)).object();
        QJsonArray files = bad["files"].toArray();
        QJsonObject one = files[0].toObject();
        for (const char *path : {"/x/../../evil.cube", "/x/run.sh"}) {
            one["path"] = path; one["relativePath"] = "";
            bad["files"] = QJsonArray{one};
            QVERIFY(TimelineFile::plan(TimelineFile::read(bytes(bad), tmp.path(), b), {"tl1"}, target)["ok"].toBool());
        }
        QCOMPARE(QDir(b + "/Imported files").entryList(QDir::Files).size(), 3);
        QVERIFY(QFile::exists(b + "/Imported files/evil.cube"));
        // cut short
        one["path"] = "/x/cut.cube"; one["size"] = "99";
        bad["files"] = QJsonArray{one};
        QVERIFY(!TimelineFile::plan(TimelineFile::read(bytes(bad), tmp.path(), b), {"tl1"}, target)["ok"].toBool());
        QVERIFY(!QFile::exists(b + "/Imported files/cut.cube"));
    }

    void fromProject()
    {
        QJsonArray items = project["timelines"].toArray();
        QJsonObject other = items[1].toObject();
        other["settings"] = QJsonObject{{"width", 640}, {"height", 360}, {"fps", "50"}};        // before clip fitting was per timeline
        items[1] = other;
        // the project was at /was before, one clip's source is not in its bin
        QJsonObject first = items[0].toObject(), state = first["state"].toObject();
        QJsonArray cs = state["clips"].toArray();
        cs << clip("x", "V1", 20, 1, "/was/media/two.mp4", "gone");
        // a timeline of a further project, and a clip with a transition into it
        QJsonObject before = clip("y", "V1", 30, 2, "/was/media/two.mp4", "gone"), linked = clip("z", "V1", 31, 4, "", "");
        before["hasTransition"] = true; before["transitionOriginalBId"] = "z";
        linked["clipKind"] = "timeline"; linked["timelineRef"] = "lnk1";
        cs << before << linked;
        state["clips"] = cs; first["state"] = state; items[0] = first;
        const QJsonObject gpucs{{"version", "1.0"},
                                {"projectSettings", QJsonObject{{"name", "Day 1"}, {"location", "/was"}, {"clipFitting", QJsonObject{{"scaling", "crop"}}}}},
                                {"projectBin", QJsonObject{{"sourceFiles", project["bin"]}}},
                                {"timelines", QJsonObject{{"active", "tl1"}, {"items", items},
                                                          {"linked", QJsonArray{QJsonObject{{"id", "lnk1"}, {"project", "/was/intro.gpucs"}}}}}}};
        const QJsonObject r = TimelineFile::read(bytes(gpucs), a, b);
        QVERIFY2(r["ok"].toBool(), qPrintable(r["error"].toString()));
        const QJsonObject read = r["timelines"].toArray()[0].toObject();
        QVERIFY(byName(clips(read), "z").isEmpty());
        QCOMPARE(byName(clips(read), "y")["hasTransition"].toBool(), false);
        QCOMPARE(byName(clips(read), "y")["transitionOriginalBId"].toString(), QString());
        QVERIFY(r["notes"].toArray()[0].toString().contains("1 clip that shows a linked timeline"));
        const QJsonArray t = r["timelines"].toArray();
        QCOMPARE(t.size(), 4);
        for (const auto &x : t) QVERIFY(!x.toObject()["inner"].toBool());      // all can be chosen
        QCOMPARE(t[1].toObject()["settings"].toObject()["fit"].toObject()["scaling"].toString(), QString("crop"));
        QCOMPARE(byName(clips(t[0].toObject()), "x")["itemPath"].toString(), a + "/media/two.mp4");
        QCOMPARE(r["files"].toArray()[0].toObject()["found"].toString(), a + "/luts/look.cube");
        const QJsonObject p = TimelineFile::plan(r, {"tl3"}, {{"dir", b}, {"nextId", 2}});
        QCOMPARE(p["timelines"].toArray().size(), 2);                          // Inner and Deep
        QCOMPARE(p["bin"].toArray().size(), 1);
    }

    void refused_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::addColumn<QString>("says");
        init();
        const QJsonObject good = QJsonDocument::fromJson(jsonOf(TimelineFile::write(project, {"tl1"}, false))).object();
        const auto with = [&good](const char *key, const QJsonValue &v) { QJsonObject o = good; o[key] = v; return bytes(o); };
        const auto withClip = [&](const char *key, const QJsonValue &v) {
            QJsonArray t = good["timelines"].toArray();
            QJsonObject tl = t[0].toObject(), s = tl["state"].toObject(); QJsonArray c = s["clips"].toArray(); QJsonObject x = c[0].toObject();
            x[key] = v; c[0] = x; s["clips"] = c; tl["state"] = s; t[0] = tl;
            return with("timelines", t);
        };
        QTest::newRow("cut short") << bytes(good).left(900) << "damaged";
        QTest::newRow("empty") << QByteArray() << "damaged";
        QTest::newRow("a list") << QByteArray("[1]") << "damaged";
        QTest::newRow("foreign") << QByteArray("{\"OTIO_SCHEMA\":\"Timeline.1\"}") << "not a timeline or project file";
        QTest::newRow("newer") << with("version", "1.1") << "newer version";
        QTest::newRow("much newer") << with("version", "2.0") << "newer version";
        QTest::newRow("version") << with("version", "x") << "version is not readable";
        QTest::newRow("no timelines") << with("timelines", QJsonArray()) << "no timeline";
        QTest::newRow("inner one missing") << with("timelines", QJsonArray{good["timelines"].toArray()[0]}) << "is missing";
        QTest::newRow("same id twice") << with("timelines", QJsonArray{good["timelines"].toArray()[2], good["timelines"].toArray()[2]}) << "id of its own";
        QTest::newRow("time is text") << withClip("startTime", "0") << "a clip is not readable";
        QTest::newRow("unknown track") << withClip("trackId", "V9") << "a clip is not readable";
        QTest::newRow("clip id twice") << withClip("clipId", "c2") << "a clip is not readable";
        QTest::newRow("effects are a list") << withClip("effects", QJsonArray()) << "a clip is not readable";
        QJsonArray round = good["timelines"].toArray();
        QJsonObject deep = round[2].toObject(), s = deep["state"].toObject();
        s["clips"] = QJsonArray{nested("back", "tl1")}; deep["state"] = s; round[2] = deep;
        QTest::newRow("circle") << with("timelines", round) << "contains itself";
        QTest::newRow("newer project") << QByteArray("{\"version\":\"1.1\",\"projectSettings\":{},\"timelines\":{\"items\":[]}}") << "newer version";
        QTest::newRow("old project") << QByteArray("{\"version\":\"1.0\",\"projectSettings\":{},\"editing\":{}}") << "no timeline";
    }
    void refused()
    {
        QFETCH(QByteArray, json);
        QFETCH(QString, says);
        const QJsonObject r = TimelineFile::read(json, tmp.path(), b);
        QVERIFY(!r["ok"].toBool());
        QVERIFY2(r["error"].toString().contains(says), qPrintable(r["error"].toString()));
    }
};

QTEST_GUILESS_MAIN(TstTimelineFile)
#include "tst_timelinefile.moc"
