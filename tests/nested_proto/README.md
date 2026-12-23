# Nested timelines: prototype

Not part of the program. Compares two ways to put a timeline into a timeline:
`--flat` (the inner clips copied into the outer GES timeline) and nested (a real
inner GES timeline). Findings and the plan: plan_nested_timelines.md (not in git).

- `nested_bridge.c`: the recommended source. The inner timeline plays in its own
  pipeline; an ordinary seekable source hands its frames to the outer one.
- `nested_source.c`: the GES clip / source types. `--gessrc` uses GES's own
  `gessrc` instead of the bridge; it can hang on seeks (kept for comparison).
- `proto_timeline.cpp`: project data -> GES timeline, flattening, cycle check.
- `nested_proto.cpp`: the harness; `run.py` makes the projects and compares.

    export NESTED_WORK=/some/work/dir GCS_GST_PREFIX=.../gstreamer/install
    . ./env.sh                 # headless, null audio sink; "env.sh gpu-mesa" for Mesa
    export NESTED_PIN_ALL=1    # RGBA canvas in CPU mode, as the program has it
    ./build.sh $NESTED_WORK/bin
    python3 run.py $NESTED_WORK/w $NESTED_WORK/bin/nested_proto picture gl

Groups: picture match trim holes holes2 whole edit life many perf; mode gl | cpu.
"whole": frame 99 always differs, the reference file itself plays it wrong.
