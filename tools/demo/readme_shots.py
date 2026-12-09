#!/usr/bin/env python3
"""The README's screenshots, from the desktop harness with made-up notes (nothing of a real card).

    make desktop && python3 tools/demo/readme_shots.py      # -> assets/shots/*.png, assets/shots/en/*.png (3x)

Uses the test harness's helpers (tools/test/run.py): the same fake recogniser, organiser and her replies.
"""
import os
import struct
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools", "test"))
import run as t  # noqa: E402

OUT = os.path.join(ROOT, "assets", "shots")
SCALE = 3
DATE = "nb date 2026-12-09 09:12:00\n"


def png(ppm, out, portrait):
    with open(ppm, "rb") as f:
        data = f.read()
    head, _, px = data.partition(b"\n")
    _, w, h, _ = head.split()
    w, h = int(w), int(h)
    rows = [px[y * w * 3:(y + 1) * w * 3] for y in range(h)]
    pix = [[tuple(r[x * 3:x * 3 + 3]) for x in range(w)] for r in rows]
    assert (w < h) == portrait, f"{out}: {w}x{h}"   # the harness keeps a portrait frame upright
    raw = bytearray()
    for row in pix:
        line = b"".join(bytes(p) * SCALE for p in row)
        for _ in range(SCALE):
            raw += b"\x00" + line
    def chunk(k, d):
        return struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d) & 0xFFFFFFFF)
    with open(out, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w * SCALE, h * SCALE, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


DEMO = {
    "zh": dict(
        said="今天三件事：周六去爬山，记得带水和雨衣；明天下午三点牙医复诊；刚看到一句话『少即是多』",
        notes=[("周六爬山", "生活", ["周末"], "周六去爬山，记得带水和雨衣。参考 [[笔记/摘录/少即是多]]。", ("准备水和雨衣", "2026-12-12")),
               ("牙医复诊", "待办", [], "明天下午三点牙医复诊。", ("下午三点牙医复诊", "2026-12-10")),
               ("少即是多", "摘录", ["句子"], "刚看到一句话：『少即是多』", None)],
        noted="记下了：新建《周六爬山》《牙医复诊》《少即是多》。",
        ask="打开爬山那篇", find="爬山", opened="打开了《周六爬山》。"),
    "en": dict(
        said="Three things today: hiking on Saturday, bring water and a raincoat; dentist tomorrow at 3 pm; and a line I just read, 'less is more'",
        notes=[("Saturday hike", "生活", ["weekend"], "Hiking on Saturday: bring water and a raincoat. See [[笔记/摘录/Less is more]].", ("Pack water and a raincoat", "2026-12-12")),
               ("Dentist", "待办", [], "Dentist tomorrow at 3 pm.", ("Dentist at 3 pm", "2026-12-10")),
               ("Less is more", "摘录", ["quotes"], "A line I just read: 'less is more'", None)],
        noted="Noted: new \"Saturday hike\", \"Dentist\", \"Less is more\".",
        ask="Open the hiking note", find="hike", opened="Opened \"Saturday hike\"."),
}


def build(lang):
    d = DEMO[lang]
    c = t.Card("readme-" + lang)
    pre = "set language en\n" if lang == "en" else ""
    w = c.wav("a.wav", 1.0)
    r = c.reply("r.json", [{"to": "新建", "title": title, "category": cat, "tags": tags, "body": body,
                            "todos": [{"text": td[0], "date": td[1]}] if td else [], "related": []}
                           for title, cat, tags, body, td in d["notes"]])
    net1 = t.her(c, "net1", [("sh", "nb note 1"), d["noted"]])
    t.talk_run(c, net1, pre + DATE + f"nb fake asr {d['said']}\nnb fake llm {r}\nnb inject {w}\nawait nb\nwait 300\n")
    # words to her: she opens a note (the inbox shows them as said to her, the entry what she did)
    w2 = c.wav("b.wav", 1.0)
    hike = f"笔记/{d['notes'][0][1]}/{d['notes'][0][0]}.md"
    net = t.her(c, "net", [("sh", "nb drop 2"), ("sh", f"nb find {d['find']}"), ("sh", f"nb open {hike}"), d["opened"]])
    t.talk_run(c, net, pre + DATE + f"nb fake asr {d['ask']}\nnb inject {w2}\nawait nb\nwait 300\n")

    shots = [   # name, script before the shot, portrait
        ("today", "nb show home\nwait 300\n", False),
        ("inbox", "nb show inbox\nwait 300\n", False),
        ("entry", "nb show inbox\nwait 300\nkey enter\nwait 400\nkey down\nkey down\nkey down\nwait 200\n", False),
        ("note", f"nb open {hike}\nwait 400\nkey down\nwait 200\n", False),
        ("feiyu", "nb show home\nwait 300\ngo feiyu\nwait 400\n", False),
        ("settings", "nb show settings\nwait 300\n", False),
        ("today-portrait", "nb tilt 1 0\nwait 900\nnb show home\nwait 300\n", True),
        ("note-portrait", f"nb tilt 1 0\nwait 900\nnb open {hike}\nwait 400\n", True),
    ]
    if lang == "zh":
        shots.append(("today-en", "set language en\nnb show home\nwait 300\n", False))
    out_dir = OUT if lang == "zh" else os.path.join(OUT, "en")
    os.makedirs(out_dir, exist_ok=True)
    for name, script, portrait in shots:
        ppm = os.path.join(c.dir, name + ".ppm")
        out = c.run(pre + DATE + "wait 2500\n" + script + f"shot {ppm}\n")
        if "SHOT" not in out:
            sys.exit(f"{lang} {name}: no shot\n{out[-600:]}")
        png(ppm, os.path.join(out_dir, name + ".png"), portrait)
        print("wrote", lang, name)


def main():
    for lang in ("zh", "en"):
        build(lang)


if __name__ == "__main__":
    main()
