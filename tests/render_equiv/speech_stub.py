#!/usr/bin/env python3
"""Stands in for `gpu-cine-studio --speech-worker` (src/core/speech/SpeechWorker.h)
in test_app_transcript.py: known lines, no model. The mode is in the file
speech_stub.mode beside the request's media: "" | "slow" | "silent" | "broken" | "nogpu" | "bits8" | "bits16"."""
import json
import os
import sys
import time

SENTENCES = ["Good morning, we are at the top of the pass.", "Look at that view!",
             "We came up from the other side of the valley, it took about two hours with the stops.",
             "The road was better than I expected.", "Wait a moment.", "Now the camera is running.",
             "From here it is all downhill, then we stop for a coffee in the first village.", "All right, let us go."]


def say(**o):
    print(json.dumps(o), flush=True)


rq = json.loads(sys.stdin.readline())
f = os.path.join(os.path.dirname(rq["media"]), "speech_stub.mode")
mode = open(f).read().strip() if os.path.exists(f) else ""
say(stage="speech")
say(language=rq["language"] or "en")
if mode.startswith("bits"):
    say(bits=int(mode[4:]))
out, t, i = [], 0.6, 0
while t < 38 and i < 400:
    s = SENTENCES[i % len(SENTENCES)]
    d = min(40 - t, 0.8 + len(s) * 0.055)
    out.append({"s": t, "e": t + d, "text": s})
    t += d + [0.3, 0.2, 2.4, 0.3, 4.2, 0.2][i % 6]
    i += 1
if mode == "silent":
    out = []
for n, line in enumerate(out):
    say(lines=[line])
    say(progress=(n + 1) / len(out))
    if n == 2 and mode == "broken":
        os.kill(os.getpid(), 11)
    if n == 2 and mode == "nogpu" and "gpu" in rq:
        say(error="no memory", gpu=True)
        sys.exit()
    if n == 2 and mode == "slow":
        sys.stdin.read()        # until the program ends us
        time.sleep(60)
say(done=True, device="CPU", ms=1)
