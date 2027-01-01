#!/usr/bin/env python3
"""Makes a network without its numbers (src/core/ml/*.onnx) for a model whose numbers the
user downloads from its author as a .safetensors file.

Each array lies there in one piece, and the ONNX file says where ("external data");
nothing is converted on the user's computer. What is not in the author's file (small
tables the exporter made) stays in the graph. As make-deeplpf-graph.py does it for a .pt.

  make-safetensors-graph.py <whole model.onnx> <author's .safetensors> <output.onnx>

eomt-ade.onnx: tue-mps/ade20k_semantic_eomt_large_512, exported with torch.onnx.export
(opset 18, without constant folding): input "pixel_values" [1,3,512,512], output "scores"
[1,150,128,128] = the sum over the queries of softmax(class, without "nothing") * sigmoid(mask).
Needs the Python packages onnx and numpy.

searaft-s.onnx / searaft-m.onnx: SEA-RAFT (https://github.com/princeton-vl/SEA-RAFT, config spring-S / spring-M,
4 iterations) the same way: inputs "first" and "second" [1,3,720,960], RGB 0..255, output "flow" [1,2,720,960] in
pixels; torch.onnx.export(..., dynamo=False, do_constant_folding=False), so that the numbers keep their names.
"""
import json
import os
import struct
import sys

import onnx
from onnx import numpy_helper

whole, numbers, out = sys.argv[1:]
raw = open(numbers, "rb").read()
n = struct.unpack("<Q", raw[:8])[0]
places = {}                     # bytes of an array -> where it lies
for name, t in json.loads(raw[8:8 + n]).items():
    if name != "__metadata__":
        a, b = (8 + n + x for x in t["data_offsets"])
        places[raw[a:b]] = a
model = onnx.load(whole)
inside = 0
for t in model.graph.initializer:
    data = numpy_helper.to_array(t).tobytes()
    if data not in places:
        inside += len(data)
        if len(data) > 300000:
            sys.exit(f"{t.name} {list(t.dims)} is not in the .safetensors")
        continue
    t.ClearField("raw_data")
    t.ClearField("float_data")
    t.data_location = onnx.TensorProto.EXTERNAL
    for k, v in (("location", os.path.basename(numbers)), ("offset", places[data]), ("length", len(data))):
        e = t.external_data.add()
        e.key, e.value = k, str(v)
model.producer_name = model.doc_string = ""
for node in model.graph.node:
    node.doc_string = ""
    del node.metadata_props[:]
open(out, "wb").write(model.SerializeToString())
print(f"{len(model.graph.initializer)} arrays, {inside} bytes of them inside, {os.path.getsize(out)} bytes")
