#!/usr/bin/env python3
"""Build Flock Off ALPR datapacks (.oalpr) from OpenStreetMap data.

Implements ALPR-ALERTS-SPEC.md §3 (dataset + pack format §3.2 + the
§3.3 catalog entry shape). Data source: OSM objects carrying the
DeFlock-style ALPR surveillance tagging. The tag filter below was
PINNED FROM RETURNED SOURCE DATA (New York state pull, 2026-11-14):

  Overpass superset query:  ["surveillance:type"~"ALPR|ANPR",i]
  Post-filter (exact):      the ';'-separated token list of
                            surveillance:type, upper-cased, contains
                            "ALPR" or "ANPR".

Verified against the NY pull: 4,837 elements; surveillance:type
values were "ALPR" (4,830) plus semicolon lists containing ALPR
("ALPR;camera", "camera;ALPR", "ALPR;speed_camera;red_light_camera",
"ALPR;speed_camera;redlight_camera"); no ANPR values in NY; a
"plate|LPR" probe returned the identical 4,837, so no other
spelling carries ALPR cameras in that dataset. man_made is NOT
required (41 of 4,837 lacked man_made=surveillance but are
ALPR-tagged cameras). The filter string is recorded verbatim in
every pack's pack.json ("tagFilter", per spec §3.1).

Pack format (§3.2): ZIP containing pack.json, ATTRIBUTION.txt,
overview.json, tiles/<gx>_<gy>.json.gz. Grid: fixed 0.5 deg cells,
gx = floor(lon*2), gy = floor(lat*2), recorded in pack.json "grid".
Camera record: {"i": "n123456789", "a": <lat*1e6>, "o": <lon*1e6>,
"k": "fixed-alpr", "s": "YYYY-MM-DD"} where "s" is the OSM
element's own last-edit date (from `out meta`), falling back to the
source snapshot date.

Usage:
  build-alpr-pack.py --states NY [--out DIR] [--work DIR] [--force]
  build-alpr-pack.py --national  [--out DIR] [--work DIR] [--force]

Raw Overpass responses are cached per state in the work dir
(raw-US-<ST>.json); cached states are reused unless --force.
Each build also writes <packfile>.info.json (the §3.3 catalog
entry with the real sha256) next to the pack.
"""

import argparse
import gzip
import hashlib
import io
import json
import math
import os
import sys
import time
import urllib.parse
import urllib.request
import zipfile
from datetime import datetime, timezone

OVERPASS_URLS = [
    "https://overpass-api.de/api/interpreter",
    "https://overpass.kumi.systems/api/interpreter",
]
USER_AGENT = ("OutpostALPRPackBuilder/1.0 "
              "(offgridtactix.com; contact support@offgridtactix.com)")
QUERY_FILTER = '["surveillance:type"~"ALPR|ANPR",i]'
ATTRIBUTION = "© OpenStreetMap contributors · ALPR data via DeFlock · ODbL"
GRID_DEF = "0.5deg cells; gx=floor(lon*2), gy=floor(lat*2)"

STATES = ["AL", "AK", "AZ", "AR", "CA", "CO", "CT", "DE", "FL", "GA",
          "HI", "ID", "IL", "IN", "IA", "KS", "KY", "LA", "ME", "MD",
          "MA", "MI", "MN", "MS", "MO", "MT", "NE", "NV", "NH", "NJ",
          "NM", "NY", "NC", "ND", "OH", "OK", "OR", "PA", "RI", "SC",
          "SD", "TN", "TX", "UT", "VT", "VA", "WA", "WV", "WI", "WY",
          "DC"]

STATE_NAMES = {
    "NY": "New York", "DC": "District of Columbia", "AL": "Alabama",
    "AK": "Alaska", "AZ": "Arizona", "AR": "Arkansas", "CA": "California",
    "CO": "Colorado", "CT": "Connecticut", "DE": "Delaware",
    "FL": "Florida", "GA": "Georgia", "HI": "Hawaii", "ID": "Idaho",
    "IL": "Illinois", "IN": "Indiana", "IA": "Iowa", "KS": "Kansas",
    "KY": "Kentucky", "LA": "Louisiana", "ME": "Maine", "MD": "Maryland",
    "MA": "Massachusetts", "MI": "Michigan", "MN": "Minnesota",
    "MS": "Mississippi", "MO": "Missouri", "MT": "Montana",
    "NE": "Nebraska", "NV": "Nevada", "NH": "New Hampshire",
    "NJ": "New Jersey", "NM": "New Mexico", "NC": "North Carolina",
    "ND": "North Dakota", "OH": "Ohio", "OK": "Oklahoma", "OR": "Oregon",
    "PA": "Pennsylvania", "RI": "Rhode Island", "SC": "South Carolina",
    "SD": "South Dakota", "TN": "Tennessee", "TX": "Texas", "UT": "Utah",
    "VT": "Vermont", "VA": "Virginia", "WA": "Washington",
    "WV": "West Virginia", "WI": "Wisconsin", "WY": "Wyoming",
}

ATTRIBUTION_TXT = """\
Camera data (c) OpenStreetMap contributors, via the DeFlock project.
Licensed under the Open Database License (ODbL) 1.0.

Attribution: OpenStreetMap contributors - ALPR data via DeFlock - ODbL

This pack is a derivative database of OpenStreetMap data. Under the
ODbL it is offered under the same license. The full license text is
available at https://opendatacommons.org/licenses/odbl/1-0/

Source: OpenStreetMap / DeFlock (objects tagged as ALPR cameras via
OSM surveillance tagging; the exact tag filter used is recorded in
pack.json, field "tagFilter", together with the source snapshot id).
"""


def overpass_query(query, tries=6):
    """Run one Overpass query, failing over between the public
    instances with escalating backoff (429/5xx are routine under
    load on overpass-api.de; kumi.systems is the fallback)."""
    body = ("data=" + urllib.parse.quote(query)).encode("utf-8")
    last = None
    for attempt in range(tries):
        url = OVERPASS_URLS[attempt % len(OVERPASS_URLS)]
        req = urllib.request.Request(
            url, data=body,
            headers={"User-Agent": USER_AGENT,
                     "Content-Type": "application/x-www-form-urlencoded"})
        try:
            with urllib.request.urlopen(req, timeout=660) as resp:
                return json.load(resp)
        except Exception as exc:
            last = exc
            wait = min(25 * (2 ** attempt), 240)
            print(f"    overpass attempt {attempt + 1} via {url} "
                  f"failed: {exc}; retrying after {wait} s", flush=True)
            time.sleep(wait)
    raise last


def overpass_state(state, workdir, force=False):
    """Fetch (or reuse the cached) Overpass data for one state.

    Two queries: nodes with `out meta` (carries each element's
    last-edit timestamp, used as the record date) and ways/relations
    with `out tags center` (coords only; their records fall back to
    the snapshot date). A single combined `out center meta` query
    proved too heavy (gateway 504) at state scale.
    """
    cache = os.path.join(workdir, f"raw-US-{state}.json")
    if os.path.exists(cache) and not force:
        with open(cache, encoding="utf-8") as fh:
            return json.load(fh), True
    area = f'area["ISO3166-2"="US-{state}"]->.a;'
    q_nodes = (f'[out:json][timeout:600];{area}'
               f'node{QUERY_FILTER}(area.a);out meta;')
    q_rest = (f'[out:json][timeout:600];{area}'
              f'way{QUERY_FILTER}(area.a);'
              f'relation{QUERY_FILTER}(area.a);out tags center;')
    p_nodes = overpass_query(q_nodes)
    time.sleep(3)
    p_rest = overpass_query(q_rest)
    payload = {
        "osm3s": p_nodes.get("osm3s", p_rest.get("osm3s", {})),
        "elements": (p_nodes.get("elements", []) +
                     p_rest.get("elements", [])),
    }
    with open(cache, "w", encoding="utf-8") as fh:
        json.dump(payload, fh)
    return payload, False


def is_alpr(tags):
    """Exact post-filter: ALPR/ANPR as a ';' token of surveillance:type."""
    raw = tags.get("surveillance:type", "")
    tokens = [t.strip().upper() for t in raw.split(";")]
    return "ALPR" in tokens or "ANPR" in tokens


def element_to_record(el, snapshot_date):
    lat = el.get("lat")
    lon = el.get("lon")
    if lat is None and "center" in el:
        lat = el["center"].get("lat")
        lon = el["center"].get("lon")
    if lat is None or lon is None:
        return None
    ts = el.get("timestamp", "")
    rec_date = ts[:10] if len(ts) >= 10 else snapshot_date
    return {
        "i": el["type"][0] + str(el["id"]),
        "a": int(round(lat * 1e6)),
        "o": int(round(lon * 1e6)),
        "k": "fixed-alpr",
        "s": rec_date,
    }


def gzip_bytes(data):
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", compresslevel=9,
                       mtime=0) as gz:
        gz.write(data)
    return buf.getvalue()


def build_pack(pack_id, region_name, catalog_name, states, outdir,
               workdir, force=False):
    elements = {}
    snapshot = None
    raw_values = {}
    skipped_nocoords = 0
    failed_states = []
    for st in states:
        try:
            payload, cached = overpass_state(st, workdir, force)
        except Exception as exc:
            # State stays uncached; a re-run resumes from here.
            failed_states.append(st)
            print(f"  {st}: FAILED ({exc}); continuing, re-run to "
                  f"resume", flush=True)
            continue
        base = payload.get("osm3s", {}).get("timestamp_osm_base", "")
        if base:
            snapshot = max(snapshot or "", base)
        for el in payload.get("elements", []):
            key = (el["type"], el["id"])
            if key not in elements:
                elements[key] = el
        print(f"  {st}: {'cached' if cached else 'fetched'} "
              f"({len(payload.get('elements', []))} elements)", flush=True)
        if len(states) > 1:
            time.sleep(3)  # Overpass politeness between state queries
    if failed_states:
        raise SystemExit(
            f"pack NOT built; {len(failed_states)} state(s) failed and "
            f"remain uncached: {', '.join(failed_states)}. Re-run the "
            f"same command to resume (cached states are reused).")
    snapshot_date = (snapshot or "")[:10]

    records = []
    for el in elements.values():
        tags = el.get("tags", {})
        if not is_alpr(tags):
            continue
        val = tags.get("surveillance:type", "")
        raw_values[val] = raw_values.get(val, 0) + 1
        rec = element_to_record(el, snapshot_date)
        if rec is None:
            skipped_nocoords += 1
            continue
        records.append(rec)
    return emit_pack(pack_id, region_name, catalog_name, records,
                     snapshot_date, outdir, raw_values,
                     skipped_nocoords)


def emit_pack(pack_id, region_name, catalog_name, records,
              snapshot_date, outdir, raw_values, skipped_nocoords=0,
              extra_meta=None):
    """Tile normalized records and write the .oalpr (§3.2)."""
    records.sort(key=lambda r: (r["i"][0], int(r["i"][1:])))

    tiles = {}
    for rec in records:
        gx = math.floor((rec["o"] / 1e6) * 2)
        gy = math.floor((rec["a"] / 1e6) * 2)
        tiles.setdefault((gx, gy), []).append(rec)

    overview = []
    for (gx, gy), recs in sorted(tiles.items()):
        overview.append({
            "g": [gx, gy],
            "c": len(recs),
            "a": int(round(sum(r["a"] for r in recs) / len(recs))),
            "o": int(round(sum(r["o"] for r in recs) / len(recs))),
        })

    version = snapshot_date
    generated = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    pack_meta = {
        "id": pack_id,
        "region": region_name,
        "format": 1,
        "source": "OpenStreetMap / DeFlock",
        "sourceSnapshot": snapshot_date,
        "generated": generated,
        "license": "ODbL-1.0",
        "attribution": ATTRIBUTION,
        "cameras": len(records),
        "tiles": len(tiles),
        "tagFilter": ('superset surveillance:type ~ "ALPR|ANPR" (i); '
                      'post-filter: surveillance:type ";" token in '
                      '{ALPR, ANPR} (case-insensitive)'),
        "grid": GRID_DEF,
    }
    if extra_meta:
        pack_meta.update(extra_meta)

    os.makedirs(outdir, exist_ok=True)
    filename = f"{pack_id}-{version}.oalpr"
    path = os.path.join(outdir, filename)
    fixed_dt = (1980, 1, 1, 0, 0, 0)

    def zi(name):
        info = zipfile.ZipInfo(name, date_time=fixed_dt)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        return info

    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED,
                         compresslevel=9) as zf:
        zf.writestr(zi("pack.json"),
                    json.dumps(pack_meta, indent=1, ensure_ascii=False))
        zf.writestr(zi("ATTRIBUTION.txt"), ATTRIBUTION_TXT)
        zf.writestr(zi("overview.json"),
                    json.dumps(overview, separators=(",", ":")))
        for (gx, gy), recs in sorted(tiles.items()):
            body = json.dumps(recs, separators=(",", ":")).encode("utf-8")
            zf.writestr(zi(f"tiles/{gx}_{gy}.json.gz"), gzip_bytes(body))

    size = os.path.getsize(path)
    digest = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            digest.update(chunk)
    sha = digest.hexdigest()

    info_entry = {
        "id": pack_id,
        "kind": "datapack",
        "name": catalog_name,
        "version": version,
        "cameras": len(records),
        "size": size,
        "sha256": sha,
        "package": f"packs/{filename}",
        "license": "ODbL-1.0",
        "attribution": ATTRIBUTION,
        "updated": version,
    }
    with open(path + ".info.json", "w", encoding="utf-8") as fh:
        json.dump(info_entry, fh, indent=1, ensure_ascii=False)

    summary = {
        "pack": path, "cameras": len(records), "tiles": len(tiles),
        "bytes": size, "sha256": sha, "version": version,
        "skippedNoCoords": skipped_nocoords,
        "surveillanceTypeValues": raw_values,
    }
    print(json.dumps(summary, indent=1, ensure_ascii=False), flush=True)
    return summary


def build_pack_geofabrik(pbf_path, outdir):
    """Build the US national pack from a Geofabrik US extract (.pbf).

    Same tag filter and pack format as the Overpass path. Ways and
    relations are resolved to the centroid of their member nodes in
    extra streaming passes, so memory stays flat (no location index
    over the whole file). Snapshot date = the PBF header's
    replication timestamp.
    """
    import osmium

    reader = osmium.io.Reader(pbf_path)
    header = reader.header()
    snapshot = header.get("osmosis_replication_timestamp") or ""
    snapshot_date = str(snapshot)[:10]
    reader.close()

    records = []
    raw_values = {}
    pending_ways = []       # (id, tags_value, [node refs], date)
    pending_rels = []       # (id, tags_value, [(type, ref)], date)
    wanted_nodes = set()    # node ids whose location we must resolve

    def tags_value(obj):
        try:
            return obj.tags.get("surveillance:type", "")
        except Exception:
            return ""

    def obj_date(obj):
        try:
            return obj.timestamp.strftime("%Y-%m-%d")
        except Exception:
            return snapshot_date

    # Pass 1: the C++ KeyFilter drops every object without a
    # surveillance:type tag before Python sees it (a Python-callback
    # scan of the full US file would take hours; objects carrying
    # the key are a tiny fraction). Exact ALPR matching is the
    # Python post-filter, same as the Overpass path.
    print("  pass 1 (KeyFilter surveillance:type scan) ...", flush=True)
    fp = (osmium.FileProcessor(pbf_path)
          .with_filter(osmium.filter.KeyFilter("surveillance:type")))
    for obj in fp:
        val = tags_value(obj)
        if not val or not is_alpr({"surveillance:type": val}):
            continue
        t = obj.type_str()
        if t == "n":
            raw_values[val] = raw_values.get(val, 0) + 1
            loc = obj.location
            records.append({
                "i": "n" + str(obj.id),
                "a": int(round(loc.lat * 1e6)),
                "o": int(round(loc.lon * 1e6)),
                "k": "fixed-alpr",
                "s": obj_date(obj),
            })
        elif t == "w":
            refs = [nd.ref for nd in obj.nodes]
            pending_ways.append((obj.id, val, refs, obj_date(obj)))
            wanted_nodes.update(refs)
        elif t == "r":
            members = [(m.type, m.ref) for m in obj.members]
            pending_rels.append((obj.id, val, members, obj_date(obj)))

    # Resolve member geometry for pending ways/relations.
    skipped = 0
    if pending_ways or pending_rels:
        rel_way_ids = {ref for _i, _v, mem, _d in pending_rels
                       for (t, ref) in mem if t == "w"}
        locs = {}
        rel_way_nodes = {}

        print("  pass 2 (member node locations) ...", flush=True)
        # IdFilter takes bare integer ids (any object type with a
        # matching id is returned; we classify by type_str()).
        fp2 = (osmium.FileProcessor(pbf_path)
               .with_filter(osmium.filter.IdFilter(
                   list(wanted_nodes) + list(rel_way_ids))))
        for obj in fp2:
            if obj.type_str() == "n":
                locs[obj.id] = (obj.location.lat, obj.location.lon)
            elif obj.type_str() == "w":
                refs = [nd.ref for nd in obj.nodes]
                rel_way_nodes[obj.id] = refs
                wanted_nodes.update(x for x in refs if x not in locs)
        if any(x not in locs for x in wanted_nodes):
            print("  pass 3 (relation member locations) ...", flush=True)
            fp3 = (osmium.FileProcessor(pbf_path)
                   .with_filter(osmium.filter.IdFilter(
                       [i for i in wanted_nodes if i not in locs])))
            for obj in fp3:
                if obj.type_str() == "n":
                    locs[obj.id] = (obj.location.lat, obj.location.lon)

        def centroid(refs):
            pts = [locs[x] for x in refs if x in locs]
            if not pts:
                return None
            return (sum(p[0] for p in pts) / len(pts),
                    sum(p[1] for p in pts) / len(pts))

        for wid, val, refs, date in pending_ways:
            c = centroid(refs)
            if c is None:
                skipped += 1
                continue
            raw_values[val] = raw_values.get(val, 0) + 1
            records.append({
                "i": "w" + str(wid),
                "a": int(round(c[0] * 1e6)),
                "o": int(round(c[1] * 1e6)),
                "k": "fixed-alpr",
                "s": date,
            })
        for rid, val, members, date in pending_rels:
            pts = []
            for t, ref in members:
                if t == "n" and ref in locs:
                    pts.append(locs[ref])
                elif t == "w":
                    c = centroid(rel_way_nodes.get(ref, []))
                    if c:
                        pts.append(c)
            if not pts:
                skipped += 1
                continue
            raw_values[val] = raw_values.get(val, 0) + 1
            records.append({
                "i": "r" + str(rid),
                "a": int(round(sum(p[0] for p in pts) / len(pts) * 1e6)),
                "o": int(round(sum(p[1] for p in pts) / len(pts) * 1e6)),
                "k": "fixed-alpr",
                "s": date,
            })

    print(f"  geofabrik scan done: {len(records)} records, "
          f"{skipped} unresolved ways/relations skipped", flush=True)
    return emit_pack("alpr-us", "United States",
                     "ALPR Cameras — United States", records,
                     snapshot_date, outdir, raw_values, skipped,
                     extra_meta={"extract": "Geofabrik north-america/us "
                                             + os.path.basename(pbf_path)})


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--states", help="comma list, e.g. NY or NY,NJ")
    ap.add_argument("--national", action="store_true",
                    help="build the US national pack (all states + DC)")
    ap.add_argument("--geofabrik", metavar="PBF",
                    help="build the US national pack from a Geofabrik "
                         "US .osm.pbf extract instead of Overpass")
    ap.add_argument("--out", default=os.path.expanduser(
        "~/workspace/offgridtactix-site/apps/packs"))
    ap.add_argument("--work", default=os.path.expanduser(
        "~/workspace/OUTPOST/tools/alpr-work"))
    ap.add_argument("--force", action="store_true",
                    help="re-fetch states even if cached")
    args = ap.parse_args()
    os.makedirs(args.work, exist_ok=True)

    if args.geofabrik:
        print(f"Building US national pack from Geofabrik extract "
              f"{args.geofabrik} ...", flush=True)
        build_pack_geofabrik(args.geofabrik, args.out)
    elif args.national:
        print("Building US national pack (alpr-us) ...", flush=True)
        build_pack("alpr-us", "United States",
                   "ALPR Cameras — United States", STATES,
                   args.out, args.work, args.force)
    elif args.states:
        sts = [s.strip().upper() for s in args.states.split(",") if s.strip()]
        if len(sts) == 1:
            st = sts[0]
            name = STATE_NAMES.get(st, st)
            print(f"Building state pack alpr-us-{st.lower()} ...", flush=True)
            build_pack(f"alpr-us-{st.lower()}", name,
                       f"ALPR Cameras — {name}", sts,
                       args.out, args.work, args.force)
        else:
            for st in sts:
                name = STATE_NAMES.get(st, st)
                print(f"Building state pack alpr-us-{st.lower()} ...",
                      flush=True)
                build_pack(f"alpr-us-{st.lower()}", name,
                           f"ALPR Cameras — {name}", [st],
                           args.out, args.work, args.force)
    else:
        ap.error("pass --states, --national or --geofabrik")


if __name__ == "__main__":
    main()
