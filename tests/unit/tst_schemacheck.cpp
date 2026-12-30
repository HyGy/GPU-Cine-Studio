// SchemaCheck (src/core/ai/SchemaCheck.h): argument validation against the
// tool input schemas, and every shipped schema stays inside the subset.
#include <QtTest>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>

#include "core/ai/McpCommon.h"
#include "core/ai/SchemaCheck.h"

namespace {
QJsonObject j(const char *s)
{
    return QJsonDocument::fromJson(QByteArray(s)).object();
}
QJsonValue v(const char *s)
{
    return QJsonDocument::fromJson(QByteArray("[") + s + "]").array().at(0);
}
}

class TstSchemaCheck : public QObject {
    Q_OBJECT
private slots:
    void validateArgs()
    {
        const QJsonObject s = j(R"({"type":"object","additionalProperties":false,"required":["clipId"],
            "properties":{"clipId":{"type":"string"},
                          "limit":{"type":"integer","minimum":1,"maximum":1000},
                          "from_s":{"type":"number","minimum":0},
                          "fields":{"type":"array","minItems":1,"items":{"type":"string","enum":["a","b"]}},
                          "opt":{"type":["string","null"]}}})");
        QCOMPARE(SchemaCheck::validate(s, v(R"({"clipId":"x"})")), QString());
        QCOMPARE(SchemaCheck::validate(s, v(R"({"clipId":"x","limit":5,"from_s":1.5,"fields":["b"],"opt":null})")), QString());
        QVERIFY(SchemaCheck::validate(s, v(R"({})")).contains("clipId is required"));
        const QString unk = SchemaCheck::validate(s, v(R"({"clipId":"x","bogus":1})"));
        QVERIFY2(unk.contains("'bogus'") && unk.contains("limit"), qPrintable(unk));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":1})")).contains("clipId must be a string"));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":"x","limit":2.5})")).contains("integer"));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":"x","limit":0})")).contains(">= 1"));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":"x","limit":1001})")).contains("<= 1000"));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":"x","from_s":-1})")).contains(">= 0"));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":"x","fields":[]})")).contains("at least 1"));
        const QString en = SchemaCheck::validate(s, v(R"({"clipId":"x","fields":["a","c"]})"));
        QVERIFY2(en.contains("fields[1]") && en.contains("one of: a, b"), qPrintable(en));
        QVERIFY(SchemaCheck::validate(s, v(R"({"clipId":"x","opt":3})")).contains("string or null"));
        QVERIFY(SchemaCheck::validate(s, v(R"([1])")).contains("must be an object"));
    }
    void subset()
    {
        QCOMPARE(SchemaCheck::checkSubset(j(R"({"type":"object","properties":{"a":{"type":"string"}},"required":["a"]})")), QString());
        QVERIFY(!SchemaCheck::checkSubset(j(R"({"type":"object","properties":{"a":{"$ref":"#/x"}}})")).isEmpty());
        QVERIFY(!SchemaCheck::checkSubset(j(R"({"type":"object","oneOf":[]})")).isEmpty());
        QVERIFY(!SchemaCheck::checkSubset(j(R"({"type":"string","format":"uri"})")).isEmpty());
        QVERIFY(!SchemaCheck::checkSubset(j(R"({"type":"object","required":["b"],"properties":{}})")).isEmpty());
        QVERIFY(!SchemaCheck::checkSubset(j(R"({"type":"widget"})")).isEmpty());
        QVERIFY(!SchemaCheck::checkSubset(j(R"({"type":"integer","default":1.5})")).isEmpty());
    }
    // Every shipped read-tool schema file + get_status: inputSchema closed
    // (additionalProperties false), outputSchema open, both in the subset,
    // annotations: the 13 read tools readOnly, the 20 edit tools typed.
    void shippedSchemas()
    {
        QDir d(QStringLiteral(GCS_SOURCE_DIR "/src/core/ai/schemas"));
        const QStringList files = d.entryList({QStringLiteral("*.json")}, QDir::Files);
        QVERIFY(files.size() >= 8);
        QList<QJsonObject> specs{Mcp::getStatusToolSpec()};
        for (const QString &f : files) {
            QFile file(d.filePath(f));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
            QVERIFY2(doc.isObject(), qPrintable(f + ": " + err.errorString()));
            QCOMPARE(doc.object().value("name").toString() + ".json", f);
            specs << doc.object();
        }
        for (const QJsonObject &s : specs) {
            const QString n = s.value("name").toString();
            const QJsonObject in = s.value("inputSchema").toObject();
            const QJsonObject out = s.value("outputSchema").toObject();
            QVERIFY2(!s.value("description").toString().isEmpty(), qPrintable(n));
            QCOMPARE(in.value("type").toString(), QStringLiteral("object"));
            QVERIFY2(in.value("additionalProperties") == QJsonValue(false), qPrintable(n));
            QVERIFY2(out.value("additionalProperties") == QJsonValue(true), qPrintable(n));
            QVERIFY2(SchemaCheck::checkSubset(in).isEmpty(), qPrintable(n + ": " + SchemaCheck::checkSubset(in)));
            QVERIFY2(SchemaCheck::checkSubset(out).isEmpty(), qPrintable(n + ": " + SchemaCheck::checkSubset(out)));
            const QJsonObject ann = s.value("annotations").toObject();
            QVERIFY2(ann.contains("readOnlyHint") && ann.contains("destructiveHint"), qPrintable(n));
            const QJsonObject props = in.value("properties").toObject();
            if (ann.value("readOnlyHint").toBool()) {
                QVERIFY2(!props.contains("expectedRevision"), qPrintable(n));
            } else {
                // Edit tools (MCP S2): typed arguments, every one described,
                // and the optimistic-concurrency check everywhere (transcribe
                // does not touch the timeline).
                QVERIFY2(n.startsWith("transcribe") || props.value("expectedRevision").toObject().value("type").toString() == "integer",
                         qPrintable(n));
                QVERIFY2(!props.isEmpty(), qPrintable(n));
                for (auto it = props.begin(); it != props.end(); ++it) {
                    const QJsonObject p = it.value().toObject();
                    QVERIFY2(p.contains("type"), qPrintable(n + "." + it.key()));
                    QVERIFY2(!p.value("description").toString().isEmpty(), qPrintable(n + "." + it.key()));
                }
            }
        }
        // Exactly these are the read-only tools.
        QStringList ro;
        for (const QJsonObject &s : specs)
            if (s.value("annotations").toObject().value("readOnlyHint").toBool()) ro << s.value("name").toString();
        ro.sort();
        QCOMPARE(ro, (QStringList{"analyze_audio", "compare_still", "get_bin_frames", "get_bin_item", "get_clip", "get_clip_monitor", "get_project", "get_proxies",
                                  "get_render_jobs", "get_render_settings", "get_status", "get_subtitles", "get_timeline",
                                  "get_transcript", "get_undo_history", "introduce", "list_ai_models", "list_bin_items",
                                  "list_clips", "list_effect_types", "list_keyframes", "list_luts", "list_objects", "list_stills",
                                  "list_timelines", "list_tracks", "list_transitions", "preview_frame", "search_transcripts"}));
    }
};

QTEST_GUILESS_MAIN(TstSchemaCheck)
#include "tst_schemacheck.moc"
