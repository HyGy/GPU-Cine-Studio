// Cases of tst_nestedtimelines.cpp. Each returns "" or what was wrong.

function media(id, track, start, dur, extra) {
    return Object.assign({ clipId: id, trackId: track, itemPath: "/m/" + id + ".mov", startTime: start, durationSeconds: dur,
                           hasVideo: track[0] === "V", hasAudio: track[0] === "A" }, extra || {})
}
function nested(id, track, start, dur, ref, extra) {
    return Object.assign(media(id, track, start, dur), { itemPath: "", clipKind: "timeline", timelineRef: ref }, extra || {})
}
function tl(id, clips, settings, tracks, master) {
    return { id: id, name: id.toUpperCase(), settings: settings || { width: 1920, height: 1080, fps: "25" },
             state: { tracks: tracks || [], clips: clips, masterVolume: master } }
}
function store(list) { var m = new Map(); list.forEach(function(t) { m.set(t.id, t) }); return m }
// a > b > c, d > b, e alone
function family() {
    return store([tl("a", [nested("1", "V1", 0, 2, "b"), nested("2", "A1", 0, 2, "b", { isLinked: true }), nested("3", "V1", 5, 2, "b")]),
                  tl("b", [nested("4", "V1", 0, 2, "c"), media("5", "V1", 2, 2)]),
                  tl("c", [media("6", "V1", 0, 3), media("7", "A1", 0, 4)]),
                  tl("d", [nested("8", "V1", 0, 2, "b")]),
                  tl("e", [media("9", "V1", 0, 1)])])
}
function same(got, want) {
    var g = JSON.stringify(got), w = JSON.stringify(want)
    return g === w ? "" : "got " + g + ", expected " + w
}
function all(list) { return list.filter(function(x) { return x !== "" }).join("; ") }
function refuses(r, part) { return !r.ok && r.reason.indexOf(part) >= 0 ? "" : "ok=" + r.ok + " reason: " + r.reason }

var cases = {
    "who contains whom": function() {
        var f = family()
        return all([same(contains(f, "a", "c"), true), same(contains(f, "c", "a"), false),
                    same(contains(f, "a", "a"), true), same(contains(f, "a", "d"), false)])
    },
    "where it is used, a linked pair once": function() {
        return all([same(usersOf(family(), "b"), [{ id: "a", name: "A", count: 2 }, { id: "d", name: "D", count: 1 }]),
                    same(usersOf(family(), "e"), [])])
    },
    "a sound only place counts": function() {
        return same(usersOf(store([tl("a", [nested("1", "A1", 0, 2, "b")]), tl("b", [])]), "b"), [{ id: "a", name: "A", count: 1 }])
    },
    "delete": function() {
        var f = family()
        return all([same(deleteProblem(f, "a"), ""), same(deleteProblem(f, "e"), ""),
                    same(deleteProblem(f, "b"), "\"B\" is used in \"A\" (2 times), \"D\". Remove it there first."),
                    same(deleteProblem(f, "b", ["a"]), "\"B\" is used in \"D\". Remove it there first."),
                    same(deleteProblem(f, "b", ["a", "d"]), "")])
    },
    "connected in both directions": function() {
        var f = family()
        return all([same(connected(f, "c"), ["a", "b", "c", "d"]), same(connected(f, "d"), ["a", "b", "c", "d"]),
                    same(connected(f, "e"), ["e"])])
    },
    "a reference to nothing": function() {
        var f = store([tl("a", [nested("1", "V1", 0, 2, "gone")])])
        return all([same(connected(f, "a"), ["a"]), same(contains(f, "a", "x"), false),
                    same(engineClips(f, "a")[0].nestedClips, [])])
    },
    "the files of a part": function() {
        var f = family(), a = engineClips(f, "a")
        return all([same(mediaPaths(a, 0, 1.5), ["/m/6.mov", "/m/7.mov"]), same(mediaPaths(a, 3, 5), []),
                    same(mediaPaths(engineClips(f, "b"), 2.5, 3), ["/m/5.mov"]),
                    same(mediaPaths(engineClips(f, "b"), 0, Infinity), ["/m/6.mov", "/m/7.mov", "/m/5.mov"]),
                    same(mediaPaths([media("t", "V1", 0, 2, { clipKind: "title" })], 0, 9), [])])
    },
    "the picture seen": function() {
        var f = family(), b = engineClips(f, "b")
        function at(clips, t) { var p = pictureAt(clips, t); return p ? p.path + " " + p.seconds + " " + p.from : "" }
        var two = [media("x", "V2", 1, 1, { sourceOffset: 4 }), media("y", "V1", 0, 3), media("z", "V1", 2, 3), media("t", "V3", 0, 9, { clipKind: "title" }), media("s", "A1", 0, 9)]
        return all([same(at(b, 0.5), "/m/6.mov 0.5 0"), same(at(b, 2.5), "/m/5.mov 0.5 0"), same(at(b, 4), ""),
                    same(at(two, 1.5), "/m/x.mov 4.5 4"), same(at(two, 0.5), "/m/y.mov 0.5 0"), same(at(two, 2.5), "/m/z.mov 0.5 0"), same(at(two, 6), "")])
    },
    "frame rates": function() {
        return all([same(rateOf("23.98") === rateOf("24000/1001"), true), same(rateOf("23.976") === rateOf("23.98"), true),
                    same(rateOf("24") === rateOf("23.98"), false), same(rateOf("29.97") === rateOf("30000/1001"), true),
                    same(rateOf("59.94") === rateOf("60"), false), same(rateOf("auto"), 0), same(rateOf(""), 0), same(rateOf(25), 25)])
    },
    "odd sizes are the even canvas": function() {
        return same(canvasOf({ width: "1919", height: 1079, fps: "25" }), { w: 1920, h: 1080, rate: 25 })
    },
    "may go in": function() {
        var f = family()
        return all([same(check(f, "a", "e"), { ok: true, reason: "", takeCanvas: false }),
                    same(check(f, "a", "c").ok, true), same(check(f, "e", "a").ok, true)])
    },
    "circles": function() {
        var f = family()
        return all([refuses(check(f, "a", "a"), "itself"), refuses(check(f, "b", "a"), "already contains"),
                    refuses(check(f, "c", "a"), "already contains"), refuses(check(f, "a", "gone"), "does not exist")])
    },
    "size and rate": function() {
        var f = store([tl("a", [media("1", "V1", 0, 1)], { width: 1920, height: 1080, fps: "23.98" }),
                       tl("b", [media("2", "V1", 0, 1)], { width: 1920, height: 1080, fps: "24000/1001" }),
                       tl("c", [media("3", "V1", 0, 1)], { width: 3840, height: 2160, fps: "23.98" }),
                       tl("d", [media("4", "V1", 0, 1)], { width: 1920, height: 1080, fps: "24" }),
                       tl("n", [], { width: "auto", height: "auto", fps: "auto" }),
                       tl("m", [media("5", "V1", 0, 1)], { width: "auto", height: "auto", fps: "auto" })])
        return all([same(check(f, "a", "b").ok, true), refuses(check(f, "a", "c"), "3840x2160"), refuses(check(f, "a", "d"), "24 fps"),
                    refuses(check(f, "a", "n"), "empty"), same(check(f, "n", "a"), { ok: true, reason: "", takeCanvas: true }),
                    refuses(check(f, "a", "m"), "no size")])
    },
    "length, picture, sound": function() {
        var f = family()
        return all([same(lengthOf(f.get("c")), 4), same(hasSound(f.get("c")), true), same(hasSound(f.get("e")), false),
                    same(hasPicture(f.get("a")), true)])
    },
    "engine clips at every depth": function() {
        var a = engineClips(family(), "a")
        return all([same(a.length, 3), same(a[0].nestedClips.length, 2), same(a[0].nestedClips[0].nestedClips.length, 2),
                    same(a[0].nestedClips[1].nestedClips, undefined), same(a[0].nestedClips[0].nestedClips[0].itemPath, "/m/6.mov")])
    },
    "engine clips: hidden, muted, solo, volume": function() {
        var tr = function(id, extra) { return Object.assign({ trackId: id, type: id[0] === "V" ? "video" : "audio" }, extra) }
        var c = [media("v1", "V1", 0, 1), media("v2", "V2", 0, 1), media("a1", "A1", 0, 1), media("a2", "A2", 0, 1)]
        var ids = function(tracks, master) {
            return engineClips(store([tl("t", c, null, tracks, master)]), "t").map(function(x) { return x.clipId + "*" + x.trackVolume }).join(" ")
        }
        return all([same(ids([tr("V2", { hidden: true }), tr("V1"), tr("A1", { muted: true }), tr("A2", { volume: 0.5 })], 0.5), "v1*0.5 a2*0.25"),
                    same(ids([tr("V2"), tr("V1"), tr("A1"), tr("A2", { solo: true })]), "v1*1 v2*1 a2*1")])
    },
    "a circle in a damaged file ends": function() {
        var f = store([tl("a", [nested("1", "V1", 0, 2, "b")]), tl("b", [nested("2", "V1", 0, 2, "a")])])
        var x = engineClips(f, "a")
        return all([same(x[0].nestedClips[0].nestedClips, []), same(connected(f, "a"), ["a", "b"]), same(contains(f, "a", "zz"), false)])
    }
}
