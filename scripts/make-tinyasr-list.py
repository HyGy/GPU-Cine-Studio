#!/usr/bin/env python3
"""Writes src/core/ml/tinyasr.json: the language packs of TinyASR as Settings >
AI > Models offers them. Addresses at the commit of today, sizes and SHA-256 from
Hugging Face, the languages from the packs themselves. Run it by hand when the
packs change:  python3 -I scripts/make-tinyasr-list.py
"""
import concurrent.futures as cf
import json
import os
import re
import struct
import urllib.request
import zlib

HF, REPO = "https://huggingface.co/", "TelegramMessenger/TinyASR"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "core", "ml", "tinyasr.json")
NAMES = {
    "af": "Afrikaans", "am": "Amharic", "ar": "Arabic", "as": "Assamese", "az": "Azerbaijani", "ba": "Bashkir", "be": "Belarusian", "bg": "Bulgarian",
    "bn": "Bengali", "bs": "Bosnian", "cs": "Czech", "da": "Danish", "de": "German", "el": "Greek", "en": "English", "es": "Spanish", "et": "Estonian",
    "fa": "Persian", "fi": "Finnish", "fr": "French", "gu": "Gujarati", "he": "Hebrew", "hi": "Hindi", "hr": "Croatian", "hu": "Hungarian", "hy": "Armenian",
    "id": "Indonesian", "is": "Icelandic", "it": "Italian", "ja": "Japanese", "ka": "Georgian", "kk": "Kazakh", "km": "Khmer", "kn": "Kannada", "ko": "Korean",
    "ky": "Kyrgyz", "lo": "Lao", "lt": "Lithuanian", "lv": "Latvian", "mk": "Macedonian", "ml": "Malayalam", "mn": "Mongolian", "mr": "Marathi", "ms": "Malay",
    "my": "Burmese", "nb": "Norwegian (Bokmål)", "nl": "Dutch", "nn": "Norwegian (Nynorsk)", "no": "Norwegian", "or": "Odia", "pa": "Punjabi", "pl": "Polish",
    "pt": "Portuguese", "ro": "Romanian", "ru": "Russian", "si": "Sinhala", "sk": "Slovak", "sl": "Slovenian", "sq": "Albanian", "sr": "Serbian", "sv": "Swedish",
    "ta": "Tamil", "te": "Telugu", "tg": "Tajik", "th": "Thai", "tk": "Turkmen", "tr": "Turkish", "tt": "Tatar", "uk": "Ukrainian", "ur": "Urdu", "uz": "Uzbek",
    "vi": "Vietnamese", "yue": "Cantonese", "zh": "Chinese", "ku": "Kurdish"}
VARIANTS = {"Latn": "Latin letters", "Cyrl": "Cyrillic letters", "Hans": "simplified", "Hant": "traditional", "Kurmanji": "Kurmanji", "Sorani": "Sorani",
            "Hira": "hiragana", "Kana": "katakana", "Bokmål": "Bokmål", "Nynorsk": "Nynorsk", "Latin-Russian": "Latin letters and Russian", "latn": "Latin letters", "Deva": "Devanagari letters", "EG": "Egypt", "Levantine": "Levant",
            "Gulf": "Gulf", "IQ": "Iraq", "MA": "Morocco", "DZ": "Algeria", "TN": "Tunisia", "LY": "Libya", "SD": "Sudan", "YE": "Yemen", "MR": "Mauritania"}


def get(url, last=None):
    for i in range(5):
        try:
            head = {"User-Agent": "python"} | ({"Range": f"bytes=0-{last}"} if last else {})
            return urllib.request.urlopen(urllib.request.Request(url, headers=head), timeout=60).read()
        except OSError:
            if i == 4:
                raise


def name(code):
    base, _, variant = code.replace("_", "-").partition("-")
    return NAMES[base] + (f" ({VARIANTS[variant]})" if variant else "")


sha = json.loads(get(f"{HF}api/models/{REPO}"))["sha"]
tree = {f["path"].split("/")[-1]: f for f in json.loads(get(f"{HF}api/models/{REPO}/tree/{sha}/models")) if f["type"] == "file"}


def entry(n):
    f = tree[n]
    return {"name": n, "url": f"{HF}{REPO}/resolve/{sha}/models/{n}", "size": f["size"], "sha256": f["lfs"]["oid"]}


def one(n):
    # the start of a pack: its settings, each a name and a text with their lengths before them
    head = zlib.decompressobj(31).decompress(get(entry(n)["url"], 65535))
    codes = {}
    for m in re.finditer(rb"lang\.(\d+)(?=[^.])", head):
        if struct.unpack("<H", head[m.start() - 2:m.start()])[0] == m.end() - m.start():
            size = struct.unpack("<H", head[m.end():m.end() + 2])[0]
            codes.setdefault(int(m[1]), head[m.end() + 2:m.end() + 2 + size].decode())
    codes = [codes[i] for i in range(len(codes))]
    assert codes, n
    names = [name(c) for c in codes]
    return {
        "id": "tinyasr-" + n.split(".")[0], "name": "TinyASR " + ", ".join(dict.fromkeys(NAMES[re.split("[-_]", c)[0]] for c in codes)), "task": "speech", "engine": "tinyasr", "family": "tinyasr",
        "language": ",".join(codes), "languageName": ", ".join(names),
        "summary": "Small and quick, runs on the processor alone. Less accurate than the large Whisper, above all with noise, music or several voices.",
        "version": sha[:7], "author": "Telegram", "homepage": HF + REPO, "licence": {"name": "Apache-2.0", "url": "https://github.com/dkaraush/tinyasr/blob/main/LICENSE"},
        "attribution": "", "trainingData": "Mostly YODAS v3, Creative Commons videos from YouTube (CC BY 3.0), say its makers.", "runtimes": [], "devices": ["cpu"],
        "files": [entry(n), entry("silero_vad.onnx.gz")]}


with cf.ThreadPoolExecutor(8) as pool:
    models = sorted(pool.map(one, [n for n in tree if n.endswith(".tzf.gz")]), key=lambda m: (m["language"].split(",")[0] == "en" and m["id"] != "tinyasr-en-ru-uk", m["languageName"]))      # (the English its makers measured comes first)
every = [c for m in models for c in m["language"].split(",")]
print(len(models), "packs,", len(every), "languages;", "in several packs:", sorted({c for c in every if every.count(c) > 1}))
with open(OUT, "w") as f:
    json.dump({"schema": 1, "runtimes": [], "models": models}, f, indent=1, ensure_ascii=False)
    f.write("\n")
