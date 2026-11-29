#!/usr/bin/env python3
"""Synthesize a tiny §3.2 .oalpr test pack: 7 cameras near
39.74,-104.99 (Denver, CO) across two 0.5-degree tiles
(-210,79) x6 and (-210,78) x1. Test data only — it goes in the
test catalog, never the staged live catalog."""
import gzip
import hashlib
import io
import json
import math
import zipfile
from pathlib import Path

OUT = Path(__file__).parent / "apps-test" / "packs"
OUT.mkdir(parents=True, exist_ok=True)

CAMS_A = [  # tile (-210, 79)
    ("t1", 39.7400, -104.9900),
    ("t2", 39.7405, -104.9895),
    ("t3", 39.7395, -104.9905),
    ("t4", 39.7500, -104.9800),
    ("t5", 39.7300, -105.0000),
    ("t6", 39.7200, -105.0400),
]
CAMS_B = [("t7", 39.3200, -104.9900)]  # tile (-210, 78)


def cell(lat, lon):
    return math.floor(lon * 2), math.floor(lat * 2)


def tile_bytes(cams):
    recs = [{"i": i, "a": int(round(lat * 1e6)), "o": int(round(lon * 1e6)),
             "k": "fixed-alpr", "s": "2026-01-15"}
            for (i, lat, lon) in cams]
    raw = json.dumps(recs).encode()
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=0) as g:
        g.write(raw)
    return buf.getvalue()


def overview(cams, gx, gy):
    return {"g": [gx, gy], "c": len(cams),
            "a": int(round(sum(c[1] for c in cams) / len(cams) * 1e6)),
            "o": int(round(sum(c[2] for c in cams) / len(cams) * 1e6))}


pack = {
    "id": "alpr-test",
    "region": "Test",
    "format": 1,
    "source": "Synthetic test data",
    "sourceSnapshot": "2026-11-14",
    "cameras": len(CAMS_A) + len(CAMS_B),
    "tiles": 2,
    "grid": "0.5deg cells; gx=floor(lon*2), gy=floor(lat*2)",
}

gxA, gyA = cell(CAMS_A[0][1], CAMS_A[0][2])
gxB, gyB = cell(CAMS_B[0][1], CAMS_B[0][2])
assert (gxA, gyA) == (-148, 83), (gxA, gyA)
assert (gxB, gyB) == (-148, 82), (gxB, gyB)

ov = [overview(CAMS_A, gxA, gyA), overview(CAMS_B, gxB, gyB)]

path = OUT / "alpr-test-2026-11-14.oalpr"
with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("pack.json", json.dumps(pack, indent=1))
    z.writestr("ATTRIBUTION.txt",
               "Synthetic test data - not for distribution.\n")
    z.writestr("overview.json", json.dumps(ov))
    z.writestr("tiles/%d_%d.json.gz" % (gxA, gyA), tile_bytes(CAMS_A))
    z.writestr("tiles/%d_%d.json.gz" % (gxB, gyB), tile_bytes(CAMS_B))

data = path.read_bytes()
sidecar = {
    "id": "alpr-test", "kind": "datapack",
    "name": "ALPR Cameras — Test", "version": "2026-11-14",
    "package": "packs/alpr-test-2026-11-14.oalpr",
    "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
    "cameras": pack["cameras"], "license": "TEST",
    "attribution": "Synthetic test data", "updated": "2026-11-14",
}
(path.with_suffix(path.suffix + ".info.json")).write_text(
    json.dumps(sidecar, indent=1))
print("wrote", path, len(data), "bytes, sha256", sidecar["sha256"])
