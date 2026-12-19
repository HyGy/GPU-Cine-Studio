#!/usr/bin/env python3
"""Shared helpers for the multiple-timeline project format (tests).

The app's project JSON replaced the single `editing` object with a `timelines`
object (plan_timeline_impl_A.md, format still "1.0"):

    "timelines": {
        "count": 1, "active": "tl1", "nextId": 2,
        "items": [{"id": "tl1", "name": "Timeline 1",
                   "settings": {"width", "height", "fps"},
                   "view": {"playhead_s", "pps", "contentX", "contentY", "trackHeight"},
                   "state": <the old `editing` object>}],
    }

`to_timelines` wraps a legacy `{"editing": state}` project dict into the new
shape (non-destructively) so test fixtures that still build an `editing`
project can be saved in the format the app now reads. `active_state` is the
inverse for the few tests that read a saved project back and need the old
`editing` object again.
"""


def to_timelines(proj):
    """Wrap proj['editing'] into proj['timelines'] (returns a NEW dict).

    Leaves `proj` untouched. The wrapped `state` is the SAME dict object as
    the original `editing` (no deep copy), so `active_state()` returns a live
    reference.
    """
    editing = proj.get("editing")
    if editing is None:
        return proj
    out = {k: v for k, v in proj.items() if k != "editing"}
    profile = (proj.get("projectSettings") or {}).get("profile") or {}
    pps = editing.get("pixelsPerSecond", 50)
    out["timelines"] = {
        "count": 1,
        "active": "tl1",
        "nextId": 2,
        "items": [{
            "id": "tl1",
            "name": "Timeline 1",
            "settings": {
                "width": profile.get("width", "auto"),
                "height": profile.get("height", "auto"),
                "fps": profile.get("fps", "auto"),
            },
            "view": {
                "playhead_s": 0,
                "pps": pps,
                "contentX": 0,
                "contentY": 0,
                "trackHeight": 121,
            },
            "state": editing,
        }],
    }
    return out


def active_state(proj):
    """The active timeline's `state` (the old `editing` object), or {}."""
    tl = proj.get("timelines") or {}
    items = tl.get("items") or []
    if not items:
        return {}
    active = tl.get("active")
    for it in items:
        if it.get("id") == active:
            return it.get("state") or {}
    return items[0].get("state") or {}
