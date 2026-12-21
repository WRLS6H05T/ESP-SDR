"""Render mock screenshots of the on-device UI (320x240, x3 nearest scale).

These follow the layout and colours in firmware/main/local_ui.c. They are
drawings, not photos of the deck screen. Run from this folder:
    python make_ui_shots.py
"""
from PIL import Image, ImageDraw, ImageFont
import math
import os

W, H = 320, 240
SCALE = 3
BG = (0x18, 0x21, 0x26)
GRID = (0x2a, 0x3a, 0x42)
TRACE = (0x37, 0xc9, 0x64)
FILL = (0x10, 0x30, 0x18)
TEXT = (0xe8, 0xee, 0xf0)
DIM = (0x8f, 0x9c, 0xa2)
ORANGE = (0xff, 0xb0, 0x3c)
HBG = (0x0d, 0x1a, 0x20)

F1 = ImageFont.truetype("C:/Windows/Fonts/consola.ttf", 9)
F2 = ImageFont.truetype("C:/Windows/Fonts/consolab.ttf", 15)
OUT = os.path.join(os.path.dirname(__file__), "fwstore", "img")


def new():
    return Image.new("RGB", (W, H), BG)


def text(d, x, y, s, f, col):
    d.text((x, y), s, font=f, fill=col, anchor="la")


def save(im, name):
    w, h = im.size
    big = im.resize((w * SCALE, h * SCALE), Image.NEAREST)
    big.save(os.path.join(OUT, name), optimize=True)


# Waterfall colour table: dark blue -> blue -> cyan -> green -> yellow.
def wf_col(v):
    stops = [(0, (8, 18, 60)), (70, (20, 60, 160)), (120, (30, 130, 210)),
             (160, (40, 200, 210)), (200, (230, 220, 70)), (255, (255, 250, 220))]
    for i in range(len(stops) - 1):
        a, ca = stops[i]
        b, cb = stops[i + 1]
        if v <= b:
            t = (v - a) / (b - a)
            return tuple(int(ca[k] + (cb[k] - ca[k]) * t) for k in range(3))
    return stops[-1][1]


def spec_levels(freq=2442, span=80):
    lv = []
    for x in range(W):
        v = 0.26 + 0.025 * math.sin(x * 0.31) + 0.02 * math.sin(x * 1.7)
        for c, h, wd in ((95, 0.47, 9), (190, 0.37, 7), (150, 0.19, 4),
                         (262, 0.15, 11), (30, 0.10, 5)):
            v += h * math.exp(-((x - c) / wd) ** 2)
        lv.append(max(0.0, min(1.0, v)))
    return lv


def main_shot():
    im = new()
    d = ImageDraw.Draw(im)
    # Top bar.
    text(d, 3, 0, "2442", F2, TEXT)
    text(d, 3 + 4 * 11 + 3, 5, "MHZ", F1, DIM)
    right = "80M AGC"
    text(d, W - 3 - len(right) * 6, 5, right, F1, TEXT)
    d.line([(0, 15), (W - 1, 15)], fill=GRID)
    # Spectrum.
    lv = spec_levels()
    cols = []
    for x in range(W):
        y = int((1.0 - lv[x]) * 95)
        for yy in range(96):
            if yy == y:
                cols.append((x, yy, TRACE))
            elif yy > y:
                cols.append((x, yy, FILL))
            elif yy in (0, 24, 48, 72, 95) or x % 40 == 0:
                cols.append((x, yy, GRID))
    for x, yy, c in cols:
        im.putpixel((x, 16 + yy), c)
    # Waterfall.
    center = [(95, 9, 1.0), (190, 7, 0.85), (150, 5, 0.55), (262, 12, 0.45)]
    for row in range(112):
        for x in range(W):
            v = 60 + 18 * math.sin(x * 0.71 + row * 0.33) + 14 * math.sin(x * 1.9 + row)
            drift = 0.35 * math.sin(row * 0.21 + x * 0.05) * 10
            for cx, wd, amp in center:
                dx = x - (cx + drift * (1 if cx > 150 else -0.4))
                v += 150 * amp * math.exp(-(dx / wd) ** 2) * (0.75 + 0.25 * math.sin(row * 0.5 + cx))
            v = max(0, min(255, v * (0.8 + 0.2 * math.sin(row * 0.17))))
            im.putpixel((x, 112 + row), wf_col(int(v)))
    # Bottom ruler scroller.
    span = 80
    shift = int((2442 * 320000 // span) % 80)
    d.rectangle([0, 224, W - 1, 239], fill=HBG)
    d.line([(0, 224), (W - 1, 224)], fill=GRID)
    d.line([(159, 226), (159, 239)], fill=ORANGE)
    d.line([(160, 226), (160, 239)], fill=ORANGE)
    for x in range(W):
        if (x + shift) % 20 == 0:
            d.line([(x, 225), (x, 229)], fill=DIM)
        elif (x + shift) % 10 == 0:
            d.line([(x, 225), (x, 227)], fill=GRID)
    for x in range(W):
        if (x + shift) % 80 != 0:
            continue
        f = 2442 + ((159 - x) * span) // (W - 1)
        s = str(f)
        w = len(s) * 6
        lx = x + 2
        if lx > W - w:
            lx = x - 2 - w
        lx = max(0, lx)
        text(d, lx, 230, s, F1, TEXT)
    save(im, "ui-main.png")


def menu_shot():
    im = new()
    d = ImageDraw.Draw(im)
    d.line([(0, 26), (W - 1, 26)], fill=GRID)
    # Cursor row (row 0).
    sy0 = 30
    d.rectangle([2, sy0, 317, sy0 + 27], fill=HBG, outline=ORANGE, width=2)
    rows = [("DC FILL", "ON"), ("AVERAGE", "OFF"), ("MAX HOLD", "OFF"),
            ("SPAN", "80M"), ("PRESET", "5500"), ("ROTATE", "0"), ("CLOSE", "")]
    title = "SETTINGS"
    tw = len(title) * 12
    text(d, (W - tw) // 2, 6, title, F2, TRACE)
    for i, (lab, val) in enumerate(rows):
        ty = 30 + i * 29 + 4
        col = TEXT if i == 0 else DIM
        text(d, 12, ty, lab, F2, col)
        if val:
            text(d, W - 12 - len(val) * 12, ty, val, F2, ORANGE if i == 0 else DIM)
    save(im, "ui-menu.png")


def keypad_shot():
    im = new()
    d = ImageDraw.Draw(im)
    d.rectangle([0, 48, W - 1, H - 1], fill=HBG)
    for y in (48, 96, 144, 192):
        d.line([(0, y), (W - 1, y)], fill=GRID)
    for x in (107, 214):
        d.line([(x, 48), (x, H - 1)], fill=GRID)
    # Cursor box around key "1" (row 0, col 0).
    d.rectangle([2, 50, 104, 93], outline=ORANGE, width=2)
    title = "SET FREQUENCY (MHZ)"
    text(d, (W - len(title) * 6) // 2, 5, title, F1, DIM)
    buf = ">2442_"
    text(d, (W - len(buf) * 12) // 2, 19, buf, F2, ORANGE)
    keys = [["1", "2", "3"], ["4", "5", "6"], ["7", "8", "9"], ["DEL", "0", "OK"]]
    colx = [53, 160, 266]
    kcol = [[TEXT] * 3, [TEXT] * 3, [TEXT] * 3, [DIM, TEXT, ORANGE]]
    for r in range(4):
        ty = 48 + r * 48 + 12
        for c in range(3):
            s = keys[r][c]
            w = len(s) * 12
            text(d, colx[c] - w // 2, ty, s, F2, kcol[r][c])
    save(im, "ui-keypad.png")


def portrait_main():
    """Main screen in 90 degree mode: 240 x 320 portrait layout."""
    w, h = 240, 320
    im = Image.new("RGB", (w, h), BG)
    d = ImageDraw.Draw(im)
    text(d, 3, 0, "2442", F2, TEXT)
    text(d, 3 + 4 * 11 + 3, 5, "MHZ", F1, DIM)
    right = "80M AGC"
    text(d, w - 3 - len(right) * 6, 5, right, F1, TEXT)
    d.line([(0, 15), (w - 1, 15)], fill=GRID)
    spec_h = 96
    peaks = ((70, 0.47, 8), (140, 0.37, 6), (112, 0.19, 4), (196, 0.15, 9), (24, 0.10, 4))
    for x in range(w):
        v = 0.26 + 0.025 * math.sin(x * 0.41) + 0.02 * math.sin(x * 2.2)
        for c, amp, wd in peaks:
            v += amp * math.exp(-((x - c) / wd) ** 2)
        v = max(0.0, min(1.0, v))
        y = int((1.0 - v) * (spec_h - 1))
        for yy in range(spec_h):
            if yy == y:
                col = TRACE
            elif yy > y:
                col = FILL
            elif yy in (0, 24, 48, 72, spec_h - 1) or x % 40 == 0:
                col = GRID
            else:
                col = BG
            im.putpixel((x, 16 + yy), col)
    wf_y, wf_h = 112, 192
    center = [(70, 8, 1.0), (140, 6, 0.85), (112, 4, 0.55), (196, 10, 0.45)]
    for row in range(wf_h):
        for x in range(w):
            v = 60 + 18 * math.sin(x * 0.71 + row * 0.33) + 14 * math.sin(x * 1.9 + row)
            drift = 0.35 * math.sin(row * 0.21 + x * 0.05) * 10
            for cx, wd, amp in center:
                dx = x - (cx + drift * (1 if cx > 112 else -0.4))
                v += 150 * amp * math.exp(-(dx / wd) ** 2) * (0.75 + 0.25 * math.sin(row * 0.5 + cx))
            v = max(0, min(255, v * (0.8 + 0.2 * math.sin(row * 0.17))))
            im.putpixel((x, wf_y + row), wf_col(int(v)))
    # Ruler at the bottom (rows 304..319).
    ry = h - 16
    span = 80
    shift = int((2442 * 320000 // span) % 80)
    d.rectangle([0, ry, w - 1, h - 1], fill=HBG)
    d.line([(0, ry), (w - 1, ry)], fill=GRID)
    cx = w // 2
    d.line([(cx - 1, ry + 2), (cx - 1, h - 1)], fill=ORANGE)
    d.line([(cx, ry + 2), (cx, h - 1)], fill=ORANGE)
    for x in range(w):
        if (x + shift) % 20 == 0:
            d.line([(x, ry + 1), (x, ry + 5)], fill=DIM)
        elif (x + shift) % 10 == 0:
            d.line([(x, ry + 1), (x, ry + 3)], fill=GRID)
    for x in range(w):
        if (x + shift) % 80 != 0:
            continue
        f = 2442 + ((cx - 1 - x) * span) // (w - 1)
        s = str(f)
        lx = x + 2
        if lx > w - len(s) * 6:
            lx = x - 2 - len(s) * 6
        lx = max(0, lx)
        text(d, lx, ry + 6, s, F1, TEXT)
    save(im, "ui-portrait.png")


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    main_shot()
    portrait_main()
    menu_shot()
    keypad_shot()
    print("saved to", OUT)
