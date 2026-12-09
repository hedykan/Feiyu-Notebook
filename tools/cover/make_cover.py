#!/usr/bin/env python3
"""The cover (README and M5Burner): the FeiyuOS cover's layout, with a slot for a photo of the device.

    python3 tools/cover/make_cover.py                     # placeholder in the slot
    python3 tools/cover/make_cover.py --photo device.png  # the device cut out (transparent PNG), standing in the slot
    python3 tools/cover/make_cover.py --photo assets/photo/device.png --m5burner   # the M5Burner listing's

Writes assets/cover.png (1280x720) and assets/cover-640.png (640x360); with --m5burner, with the
line 随身灵感仓库 under the title, assets/m5burner-cover.png (1920x1080). Needs Pillow and a
CJK font (macOS: Hiragino Sans GB; elsewhere pass --font).
"""
import argparse
import os

from PIL import Image, ImageDraw, ImageFont, ImageOps

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
S = 2   # drawn at twice 640x360 (three times for the store: --m5burner)

BG = (16, 22, 30)         # the FeiyuOS cover's
TITLE = (240, 244, 248)
TEAL = (94, 200, 180)
GREY = (170, 180, 190)
DIM = (88, 96, 105)
PURPLE = (0x68, 0x21, 0x7a)   # the notebook's bottom bar (VS Code purple)
FRAME = (44, 52, 64)

FONTS = ["/System/Library/Fonts/Hiragino Sans GB.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
         "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc"]


def font(path, size, index=0):
    return ImageFont.truetype(path, size * S, index=index)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--photo", help="a photo of the device, cropped to fill the slot")
    ap.add_argument("--font", help="a CJK font file")
    ap.add_argument("--out", default=os.path.join(ROOT, "assets"))
    ap.add_argument("--m5burner", action="store_true", help="the store's cover: 随身灵感仓库 under the title")
    a = ap.parse_args()
    global S
    if a.m5burner:
        S = 3   # 1920x1080: the store shows it large
    fp = a.font or next((f for f in FONTS if os.path.exists(f)), None)
    if not fp:
        raise SystemExit("no CJK font found: pass --font")

    W, H = 640 * S, 360 * S
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    x0 = 36 * S

    dy = 0
    if a.m5burner:   # the store's: what it is, first
        d.text((x0, 40 * S), "Feiyu Notebook", font=font(fp, 38), fill=TITLE)
        d.text((x0, 96 * S), "随身灵感仓库", font=font(fp, 30), fill=TEAL)
        d.text((x0 + 2 * S, 140 * S), "A pocket vault for ideas", font=font(fp, 13), fill=GREY)
        d.text((x0, 168 * S), "肥鱼笔记本 · Cardputer ADV", font=font(fp, 16), fill=TEAL)
        dy = 30 * S
    else:
        d.text((x0, 70 * S), "Feiyu Notebook", font=font(fp, 38), fill=TITLE)
        d.text((x0, 128 * S), "肥鱼笔记本 · Cardputer ADV", font=font(fp, 20), fill=TEAL)
    d.text((x0, 166 * S + dy), "按住说一句话，大肥鱼帮你记进笔记", font=font(fp, 15), fill=GREY)
    d.text((x0, 190 * S + dy), "不联网也能记，联网后自动整理", font=font(fp, 15), fill=GREY)

    # three chips: what it is, in a word each
    x, y = x0, 234 * S + dy
    small = font(fp, 12)
    for word in ("Obsidian 笔记库", "离线可记", "中文 / English"):
        tw = d.textlength(word, font=small)
        d.rounded_rectangle((x, y, x + tw + 20 * S, y + 26 * S), radius=5 * S, fill=PURPLE)
        d.text((x + 10 * S, y + 6 * S), word, font=small, fill=TITLE)
        x += tw + 30 * S

    # the device, upright, on the right: a cut-out photo (transparent background) fitted into the slot,
    # or a placeholder of the same shape
    sx, sy, sw, sh = 404 * S, 22 * S, 206 * S, 318 * S
    if a.photo:
        ph = ImageOps.exif_transpose(Image.open(a.photo)).convert("RGBA")
        ph = ph.crop(ph.getbbox() or (0, 0, ph.width, ph.height))   # trim the transparent edges
        k = min(sw / ph.width, sh / ph.height)
        ph = ph.resize((round(ph.width * k), round(ph.height * k)), Image.LANCZOS)
        im.paste(ph, (sx + (sw - ph.width) // 2, sy + (sh - ph.height) // 2), ph)
    else:
        d.rounded_rectangle((sx, sy, sx + sw, sy + sh), radius=14 * S, outline=FRAME, width=2 * S)
        t = "竖屏整机照片"
        f = font(fp, 13)
        d.text((sx + (sw - d.textlength(t, font=f)) / 2, sy + sh / 2 - 10 * S), t, font=f, fill=DIM)

    # 大肥鱼 in front of the device, at its lower right
    m = Image.open(os.path.join(HERE, "mascot.png")).convert("RGBA")
    k = 4 * S
    m = m.resize((m.width * k, m.height * k), Image.NEAREST)
    im.paste(m, (sx + sw - m.width + 16 * S, sy + sh - m.height + 14 * S), m)

    if not a.m5burner:
        d.text((x0, 322 * S), "github.com/hedykan/Feiyu-Notebook", font=font(fp, 11), fill=DIM)

    os.makedirs(a.out, exist_ok=True)
    if a.m5burner:
        im.save(os.path.join(a.out, "m5burner-cover.png"))
        print("wrote", os.path.join(a.out, "m5burner-cover.png"))
        return
    im.save(os.path.join(a.out, "cover.png"))
    im.resize((640, 360), Image.LANCZOS).save(os.path.join(a.out, "cover-640.png"))
    print("wrote", os.path.join(a.out, "cover.png"), "and cover-640.png")


if __name__ == "__main__":
    main()
