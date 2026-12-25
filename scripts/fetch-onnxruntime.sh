#!/bin/bash
# Downloads the runtimes of src/core/ml/models.json (ONNX Runtime and its GPU
# plugin) into external_libs/onnxruntime/, checked against the size and SHA-256
# written there. Only the "ai-worker" test needs them: the app downloads its
# own when the user asks for a model.
set -eu
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/external_libs/onnxruntime"
mkdir -p "$OUT"
python3 -I -c '
import json, sys
for r in json.load(open(sys.argv[1]))["runtimes"]:
    for f in r["files"]:
        print(f["sha256"], f["name"], f["url"])
' "$ROOT/src/core/ml/models.json" | while read -r sha name url; do
    if echo "$sha  $OUT/$name" | sha256sum --check --status 2>/dev/null; then
        echo "there already: $name"
        continue
    fi
    curl --fail --location --proto '=https' --output "$OUT/$name.part" "$url"
    echo "$sha  $OUT/$name.part" | sha256sum --check --quiet
    mv "$OUT/$name.part" "$OUT/$name"
    echo "downloaded: $name"
done
