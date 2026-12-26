#!/usr/bin/env python3
"""Writes src/core/ml/buzzasr.json: the BuzzASR speech models, one for each
language, as Settings > AI Models offers them. Addresses at the commit of today,
sizes and SHA-256 from Hugging Face, the makers' own measurements from their
README. Run it by hand when the models change:  python3 -I scripts/make-buzzasr-list.py
"""
import concurrent.futures as cf
import hashlib
import json
import os
import urllib.request

HF = "https://huggingface.co/"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "core", "ml", "buzzasr.json")
NAMES = {"cantonese": "Cantonese", "northern-sotho": "Northern Sotho", "sorani-kurdish": "Sorani Kurdish", "oriya": "Odia",
         "mandarin": "Chinese (Mandarin)", "fulah": "Fula", "luganda": "Ganda"}
CODES = {"cmn": "zh", "nb": "no", "jv": "jw", "fil": "tl"}     # as Whisper's list has them


def get(url):
    for i in range(5):
        try:
            return urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "python"}), timeout=60).read()
        except OSError:
            if i == 4:
                raise


def one(repo):
    info = json.loads(get(f"{HF}api/models/{repo}?blobs=true"))
    sha, name = info["sha"], repo.split("/")[1]
    assert info["cardData"]["license"] == "mit", repo
    big = [f for f in info["siblings"] if f["rfilename"] == "model.safetensors"][0]
    vocab = get(f"{HF}{repo}/resolve/{sha}/vocab.json")
    gen = json.loads(get(f"{HF}{repo}/raw/{sha}/generation_config.json"))
    size = json.loads(get(f"{HF}{repo}/raw/{sha}/config.json"))["vocab_size"]
    words = json.loads(vocab)
    # whisper.cpp must find the special tokens right after the words (patches/whisper)
    assert sorted(words.values()) == list(range(len(words))) and size - len(words) == 1609, (repo, size, len(words))
    row = [[c.strip(" *") for c in l.strip("|").split("|")] for l in get(f"{HF}{repo}/raw/{sha}/README.md").decode().splitlines() if l.startswith("| Combined")][0]
    ours, plain = float(row[1]), float(row[3])
    title = NAMES.get(name, name.capitalize())
    code = CODES.get(info["cardData"]["language"], info["cardData"]["language"])
    return {
        "id": "buzzasr-" + code, "name": "BuzzASR " + title, "task": "speech", "engine": "whisper", "wordTimes": "large-v3",
        "family": "buzzasr", "language": code, "languageName": title, "prompt": gen["language"], "errors": ours, "errorsPlain": plain,
        "summary": f"Whisper large v3 trained further for one language: {title}. Wrong letters as its makers measured it: {ours:g} %, plain Whisper large v3 {plain:g} %.",
        "version": sha[:7], "author": "Shivam Singh, Aditya Yadavalli, Catherine Arnett, Alex Warstadt", "homepage": HF + repo,
        "licence": {"name": "MIT", "url": f"{HF}{repo}/blob/{sha}/README.md"}, "attribution": "",
        "trainingData": "FLEURS, Mozilla Common Voice 25 and the Goldfish texts, say its makers.", "runtimes": [], "devices": ["gpu", "cpu"],
        "files": [
            {"name": "model.safetensors", "url": f"{HF}{repo}/resolve/{sha}/model.safetensors", "size": big["size"], "sha256": big["lfs"]["sha256"]},
            {"name": "vocab.json", "url": f"{HF}{repo}/resolve/{sha}/vocab.json", "size": len(vocab), "sha256": hashlib.sha256(vocab).hexdigest()},
            {"name": "ggml-silero-v6.2.0.bin", "url": HF + "ggml-org/whisper-vad/resolve/9ffd54a1e1ee413ddf265af9913beaf518d1639b/ggml-silero-v6.2.0.bin",
             "size": 885098, "sha256": "2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987"}]}


repos = [m["id"] for m in json.loads(get(HF + "api/models?author=BuzzASR&limit=500"))]
with cf.ThreadPoolExecutor(8) as pool:
    models = sorted(pool.map(one, repos), key=lambda m: m["languageName"])
assert len({m["id"] for m in models}) == len(models)
with open(OUT, "w") as f:
    json.dump({"schema": 1, "runtimes": [], "models": models}, f, indent=1, ensure_ascii=False)
    f.write("\n")
print(len(models), "models;", sum(m["errors"] >= m["errorsPlain"] for m in models), "are not better than plain Whisper by their makers' numbers")
