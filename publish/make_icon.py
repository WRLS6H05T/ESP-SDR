"""Make the store icon (512 x 512 PNG): spectrum trace over a waterfall band."""
from PIL import Image, ImageDraw
import math
import os

S = 512
BG = (0x18, 0x21, 0x26)
GRID = (0x2a, 0x3a, 0x42)
TRACE = (0x37, 0xc9, 0x64)
ORANGE = (0xff, 0xb0, 0x3c)
OUT = os.path.join(os.path.dirname(__file__), "fwstore", "img", "icon.png")

im = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(im)
d.rounded_rectangle([0, 0, S - 1, S - 1], radius=96, fill=BG)
# Grid.
for i in range(1, 4):
    d.line([(i * S // 4, 70), (i * S // 4, 330)], fill=GRID, width=4)
for j in range(1, 3):
    d.line([(56, 70 + j * 86), (S - 56, 70 + j * 86)], fill=GRID, width=4)
d.line([(56, 70), (S - 56, 70)], fill=GRID, width=4)
d.line([(56, 328), (S - 56, 328)], fill=GRID, width=4)


def level(u):
    v = 0.26 + 0.05 * math.sin(u * 17.0) + 0.03 * math.sin(u * 41.0)
    for c, h, w in ((0.28, 0.52, 0.09), (0.60, 0.42, 0.07), (0.80, 0.26, 0.06)):
        v += h * math.exp(-((u - c) / w) ** 2)
    return max(0.05, min(0.95, v))


# Spectrum trace and fill.
pts = []
for x in range(56, S - 56, 4):
    u = (x - 56) / (S - 112)
    pts.append((x, int(328 - level(u) * 240)))
fill = [(56, 328)] + pts + [(S - 57, 328)]
d.polygon(fill, fill=(0x10, 0x30, 0x18, 255))
d.line(pts, fill=TRACE, width=12, joint="curve")
# Waterfall band at the bottom.
wf = Image.new("RGB", (S - 112, 92))
wp = wf.load()
for y in range(92):
    for x in range(S - 112):
        u = x / (S - 112)
        v = 0.30 + 0.08 * math.sin(x * 0.05 + y * 0.3) + 0.05 * math.sin(x * 0.17 - y * 0.2)
        for c, w in ((0.28, 0.055), (0.60, 0.045), (0.80, 0.04)):
            v += 0.55 * math.exp(-((u - c) / w) ** 2)
        v = max(0.0, min(1.0, v))
        stops = [(0.0, (8, 18, 60)), (0.35, (20, 70, 170)), (0.55, (30, 160, 210)),
                 (0.72, (70, 215, 180)), (0.88, (235, 225, 80)), (1.0, (255, 250, 220))]
        col = stops[-1][1]
        for k in range(len(stops) - 1):
            a, ca = stops[k]
            b, cb = stops[k + 1]
            if v <= b:
                t = (v - a) / (b - a)
                col = tuple(int(ca[q] + (cb[q] - ca[q]) * t) for q in range(3))
                break
        wp[x, y] = col
mask = Image.new("L", wf.size, 0)
ImageDraw.Draw(mask).rounded_rectangle([0, 0, wf.size[0] - 1, wf.size[1] - 1], radius=18, fill=255)
im.paste(wf, (56, 366), mask)
# Small orange tune marker in the ruler area.
d.rounded_rectangle([S // 2 - 6, 470, S // 2 + 6, 492], radius=5, fill=ORANGE)

os.makedirs(os.path.dirname(OUT), exist_ok=True)
im.save(OUT)
print("saved", OUT, im.size)
