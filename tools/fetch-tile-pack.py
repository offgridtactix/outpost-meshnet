#!/usr/bin/env python3
"""Fetch a starter OSM tile pack for the Outpost T-Deck basemap (0.9.19).

Tiles land in the stock layout: <out>/maps/osm/<z>/<x>/<y>.png, each
quantized to an 8-bit palette PNG like the stock starter kits.
Source: tile.opentopomap.org - map data (c) OpenStreetMap contributors, ODbL; map style (c) OpenTopoMap, CC-BY-SA.

The tile CDN rate-limits sustained fetching from some networks by
serving a fixed placeholder image, so every tile is validated: a
response is accepted only if it decodes, is not byte-identical to
another tile, and is not near-uniform white. Rejected tiles retry
with backoff; requests are slow-paced and spread over the a/b/c
hostnames. Volume stays at the ~156 tiles of the pack itself.
"""
import hashlib
import io
import math
import os
import sys
import time
import urllib.request

from PIL import Image

CENTER_LAT, CENTER_LON = 39.8283, -98.5795  # example default (US center) — set to your area
TIERS = [(11, 25.0), (12, 25.0), (13, 9.0), (14, 4.5)]  # (zoom, radius_km)
UA = "OutpostTilePack/1.0 (starter pack for offline Meshtastic-class device; contact support@offgridtactix.com)"
OUT = sys.argv[1] if len(sys.argv) > 1 else "release/map-tiles-starter"
PACE_S = 1.6


def tile_range(lat, lon, radius_km, z):
    n = 1 << z
    dlat = radius_km / 110.574
    dlon = radius_km / (111.320 * math.cos(math.radians(lat)))

    def xy(la, lo):
        la = max(-85.0511, min(85.0511, la))
        x = int((lo + 180.0) / 360.0 * n)
        latr = math.radians(la)
        y = int((1.0 - math.log(math.tan(latr) + 1.0 / math.cos(latr)) / math.pi) / 2.0 * n)
        return x, y

    x0, y1 = xy(lat + dlat, lon - dlon)
    x1, y0 = xy(lat - dlat, lon + dlon)
    return (max(0, min(x0, x1)), max(0, min(y0, y1)), min(n - 1, max(x0, x1)), min(n - 1, max(y0, y1)))


def looks_real(data):
    """True if data decodes to a plausible rendered map tile."""
    try:
        img = Image.open(io.BytesIO(data)).convert("RGB")
    except Exception:
        return False
    if img.size != (256, 256):
        return False
    px = img.getdata()
    white = sum(1 for p in px if p == (255, 255, 255))
    if white / len(px) > 0.55:  # placeholder / blank tile signature
        return False
    colors = img.getcolors(1 << 24)
    return colors is None or len(colors) > 60


def fetch_raw(z, x, y, host):
    url = f"https://{host}.tile.opentopomap.org/{z}/{x}/{y}.png"
    req = urllib.request.Request(url, headers={"User-Agent": UA, "Accept": "*/*"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        return resp.read()


def main():
    jobs = []
    for z, radius in TIERS:
        x0, y0, x1, y1 = tile_range(CENTER_LAT, CENTER_LON, radius, z)
        print(f"z{z}: radius {radius} km -> x {x0}..{x1}, y {y0}..{y1} ({(x1-x0+1)*(y1-y0+1)} tiles)", flush=True)
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                jobs.append((z, x, y))

    hosts = ["a", "b", "c"]
    seen_hashes = {}
    pending = list(jobs)
    done = 0
    total_bytes = 0
    for attempt in range(4):
        if not pending:
            break
        if attempt:
            wait = 45 * attempt
            print(f"retry pass {attempt}: {len(pending)} tiles, waiting {wait}s", flush=True)
            time.sleep(wait)
        retry = []
        for i, (z, x, y) in enumerate(pending):
            dest = os.path.join(OUT, "maps", "opentopomap", str(z), str(x), f"{y}.png")
            if os.path.exists(dest):
                done += 1
                total_bytes += os.path.getsize(dest)
                continue
            try:
                data = fetch_raw(z, x, y, hosts[(i + attempt) % 3])
            except Exception as e:
                print(f"  {z}/{x}/{y}: fetch error {e}", flush=True)
                retry.append((z, x, y))
                continue
            time.sleep(PACE_S)
            h = hashlib.md5(data).hexdigest()
            if not looks_real(data) or h in seen_hashes:
                retry.append((z, x, y))  # placeholder or duplicate: try again later
                continue
            seen_hashes[h] = (z, x, y)
            img = Image.open(io.BytesIO(data)).convert("RGB")
            pal = img.quantize(colors=256, method=Image.MEDIANCUT)
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            pal.save(dest, optimize=True)
            done += 1
            total_bytes += os.path.getsize(dest)
        pending = retry
    print(f"done: {done}/{len(jobs)} tiles, {total_bytes} bytes ({total_bytes/1048576:.2f} MiB)")
    if pending:
        print("FAILED tiles:", pending)
        sys.exit(1)


if __name__ == "__main__":
    main()
