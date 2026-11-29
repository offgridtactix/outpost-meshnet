#!/usr/bin/env python3
"""Rasterize the console's Area 51 SRTM topo SVG into the app's
background asset (0.9.37 Part 11). Same terrain, same window: the
polylines ARE the console's embedded field. Rendered at 2x the SVG
viewBox with 2x supersampling; strokes keep the console's two
tiers (regular contours alpha 38, index contours alpha 61 — the
SVG's own stroke-opacities 0.15 / 0.24) at 2px-class final weight
over pure black."""
from pathlib import Path
import re
from PIL import Image, ImageDraw

SVG = str(Path.home() / "workspace/tmp-chrome/topo-area51.svg")  # local asset input
text = open(SVG, encoding="utf-8").read()

m = re.search(r'viewBox="0 0 ([\d.]+) ([\d.]+)"', text)
VW, VH = float(m.group(1)), float(m.group(2))
print(f"viewBox {VW} x {VH}")

# Split into the two stroke groups, in document order.
groups = re.findall(
    r'<g fill="none" stroke="#ffb300" stroke-width="([\d.]+)" '
    r'stroke-opacity="([\d.]+)"[^>]*>(.*?)</g>', text, re.S)
print(f"{len(groups)} stroke groups")
assert len(groups) == 2, groups

S = 2          # final scale vs viewBox units
SS = 2         # supersampling
FW, FH = round(VW * S), round(VH * S)
DW, DH = FW * SS, FH * SS
k = S * SS     # viewBox unit -> draw px

overlay = Image.new("RGBA", (DW, DH), (0, 0, 0, 0))
d = ImageDraw.Draw(overlay)
cmd = re.compile(r'([ML])([-\d.]+) ([-\d.]+)')

total_pts = 0
for width_s, opacity_s, body in groups:
    width = max(1, round(float(width_s) * k))
    alpha = round(float(opacity_s) * 255)
    color = (255, 179, 0, alpha)
    for d_attr in re.findall(r'<path d="([^"]+)"', body):
        pts = []
        for c, xs, ys in cmd.findall(d_attr):
            if c == 'M' and pts:
                d.line(pts, fill=color, width=width, joint="curve")
                total_pts += len(pts)
                pts = []
            pts.append((float(xs) * k, float(ys) * k))
        if pts:
            if len(pts) == 1:
                x, y = pts[0]
                r = width / 2
                d.ellipse([x - r, y - r, x + r, y + r], fill=color)
            else:
                d.line(pts, fill=color, width=width, joint="curve")
            total_pts += len(pts)
print(f"drew {total_pts} points")

overlay = overlay.resize((FW, FH), Image.LANCZOS)
base = Image.new("RGBA", (FW, FH), (0, 0, 0, 255))
out = Image.alpha_composite(base, overlay).convert("RGB")
print(f"final canvas {out.size}")

# --- proofs on the asset itself ---
px = out.load()
corners = [px[0, 0], px[FW - 1, 0], px[0, FH - 1], px[FW - 1, FH - 1]]
print("corners:", corners)
# Pure-black proof, honestly stated: the base layer is (0,0,0) by
# construction; after compositing, EVERY pixel must be either pure
# black or amber ink over black (B == 0, G <= R, at the amber hue
# ratio). A contour touching a corner is ink, not base color.
bad = 0
for y in range(FH):
    for x in range(FW):
        r, g, b = px[x, y]
        if (r, g, b) == (0, 0, 0):
            continue
        if b != 0 or g > r or abs(g - round(r * 179 / 255)) > 3:
            bad += 1
print("non-black non-amber pixels:", bad)
assert bad == 0, "base is not pure black / ink is not amber"
# count non-black pixels + the peak stroke color
import collections
hist = out.convert("L").histogram()
nonblack = sum(hist[1:])
print(f"non-black pixels: {nonblack} ({100.0*nonblack/(FW*FH):.1f}%)")
mx = (0, 0, 0)
for y in range(0, FH, 7):
    for x in range(0, FW, 7):
        p = px[x, y]
        if p[1] > mx[1]:
            mx = p
print("brightest sampled stroke pixel (index tier ~ (61,43,0)):", mx)

out.save("/tmp/topo_area51.png")
out.save("/tmp/topo_area51_lossless.webp", lossless=True)
out.save("/tmp/topo_area51_q90.webp", quality=90)
import os
for f in ("/tmp/topo_area51.png", "/tmp/topo_area51_lossless.webp",
          "/tmp/topo_area51_q90.webp"):
    print(f, os.path.getsize(f), "B")

# --- cover-fit simulation on a 1440x3200 phone ---
tw, th = 1440, 3200
scale = max(tw / FW, th / FH)
rw, rh = round(FW * scale), round(FH * scale)
sim = out.resize((rw, rh), Image.LANCZOS)
ox, oy = (rw - tw) // 2, (rh - th) // 2
sim = sim.crop((ox, oy, ox + tw, oy + th))
sp = sim.load()
sc = [sp[0, 0], sp[tw - 1, 0], sp[0, th - 1], sp[tw - 1, th - 1],
      sp[tw // 2, 4], sp[tw // 2, th - 5]]
print("cover-sim corner/edge samples:", sc)
bad2 = 0
for y in range(0, th, 3):
    for x in range(0, tw, 3):
        r, g, b = sp[x, y]
        if (r, g, b) == (0, 0, 0):
            continue
        if b > 2 or g > r + 2:
            bad2 += 1
print("cover-sim non-black non-amber samples:", bad2)
assert bad2 == 0, "cover render base not pure black"
print("PURE BLACK PROVEN (asset + cover render)")
