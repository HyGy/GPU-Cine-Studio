#!/usr/bin/env python3
"""Makes src/core/ml/deeplpf.onnx: DeepLPF's network without its numbers.

The numbers stay in the author's file (.pt), which the user downloads: a .pt is
an uncompressed zip, so each array lies there in one piece, and the ONNX file
says where ("external data"). Nothing is converted on the user's computer.

  make-deeplpf-graph.py <whole model.onnx> <author's .pt> <output.onnx>

The first is exported once with torch.onnx.export (opset 18, input "image"
[1,3,512,960], output "result"). Needs the Python packages onnx and torch.
"""
import os
import struct
import sys
import zipfile

import numpy as np
import onnx
import torch
from onnx import numpy_helper

whole, pt, out = sys.argv[1:]
weights = {k: v.contiguous().numpy() for k, v in torch.load(pt, map_location="cpu", weights_only=True).items()}
raw = open(pt, "rb").read()
places = {}                     # bytes of an array -> where it lies
for i in zipfile.ZipFile(pt).infolist():
    if "/data/" not in i.filename:
        continue
    if i.compress_type != zipfile.ZIP_STORED:
        sys.exit("the .pt is compressed")
    name, extra = struct.unpack("<HH", raw[i.header_offset + 26:i.header_offset + 30])
    at = i.header_offset + 30 + name + extra
    places[raw[at:at + i.file_size]] = at
model = onnx.load(whole)
for t in model.graph.initializer:
    a = numpy_helper.to_array(t)
    if not any(w.shape == a.shape and np.array_equal(w, a) for w in weights.values()) or a.tobytes() not in places:
        sys.exit(t.name + " is not in the .pt")
    t.ClearField("raw_data")
    t.ClearField("float_data")
    t.data_location = onnx.TensorProto.EXTERNAL
    for k, v in (("location", os.path.basename(pt)), ("offset", places[a.tobytes()]), ("length", a.nbytes)):
        e = t.external_data.add()
        e.key, e.value = k, str(v)
model.producer_name = model.doc_string = ""
for n in model.graph.node:
    n.doc_string = ""
open(out, "wb").write(model.SerializeToString())
print(f"{len(model.graph.initializer)} arrays, {os.path.getsize(out)} bytes")
