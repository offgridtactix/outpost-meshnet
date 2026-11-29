#!/usr/bin/env python3
"""oapp-validate -- Outpost Expansion App (.oapp) package validator and
catalog tool (APPS.md Part 12, P0).

Dependency-free Python 3 (stdlib only). Usage:

  oapp_validate.py <pkg.oapp | pkg-dir> [more paths...]
      Validate one or more packages. A directory is treated as an
      unpacked package (same checks, minus zip structure; sha256/size
      are reported as n/a because there are no .oapp bytes yet).
  oapp_validate.py --build <srcdir> -o <file.oapp>
      Zip a package source dir deterministically, then validate it.
  oapp_validate.py --emit-catalog <pkg-dir> [-o catalog.json]
      Validate every *.oapp in <pkg-dir>; if all pass, emit catalog.json
      built from their manifests plus computed size/sha256 (APPS.md 3.3).
  oapp_validate.py --check-catalog <apps-dir>
      Verify <apps-dir>/catalog.json: every entry's package exists
      under <apps-dir>, size/sha256 match the file bytes, descriptive
      fields match the package manifest, and each package validates.

Exit codes: 0 = everything passed (warnings allowed), 1 = at least one
FAIL, 2 = usage error.

Checks (APPS.md): zip structure and path safety (3.1), manifest schema
and identity rules (3.2/3.3), API level within the known range (5.4),
subset lint and banned globals (5.1/Part 6 deliberate absences),
capability vocabulary validity and declared-vs-used cross-check
(10.3), size caps (3.2).

API 2 (0.9.52, ALPR-ALERTS-SPEC): the `map-layer`, `alerts`, and
`ble-scan` capabilities; map_layers manifest blocks (4.3) — a package
declaring map_layers without the `map-layer` capability FAILS; and
the catalog's `datapacks` section (3.3), emitted from the packs/
sibling directory (each *.oalpr plus its optional .info.json
sidecar) and verified on --check-catalog like app packages.
"""

import hashlib
import json
import re
import struct
import sys
import zipfile
from datetime import datetime, timezone
from pathlib import Path

HARD_SIZE_CAP = 1_000_000      # APPS.md 3.2: hard cap 1 MB in v1
TYPICAL_SIZE = 256_000         # APPS.md 3.2: typical app <= 256 KB
ICON_MAX = 96                  # APPS.md 3.1: icon.png 96x96 max
API_LEVEL_KNOWN = 2            # APPS.md 5.4 + ALPR spec 4: OUTPOST_API = 2
PLATFORMS = {"deck", "android"}            # APPS.md Part 11
CAP_VOCAB = {"rf-feed", "packets", "send", "listen",
             "position", "nodes", "sensors", "storage",
             # API 2 (ALPR spec 4.3)
             "map-layer", "alerts", "ble-scan"}
# ALPR spec 4.3: the closed map-layer glyph vocabulary.
GLYPH_VOCAB = {"camera", "pin", "tower", "dot", "drone", "person"}
# ALPR spec 4.3/5.4: the v1a callout action vocabulary.
LAYER_ACTIONS = {"mute"}
EXECUTABLE_EXTS = {".so", ".dex", ".wasm", ".oapp", ".exe", ".dll"}

ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]*$")
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")

# --- Capability mapping (APPS.md 10.3 + Part 6) -------------------------
# (namespace, function) -> capability. Unlisted functions fall back to
# the namespace default below. ui/time/log map to no capability (core
# surface). mesh.me / mesh.rooms / mesh.ping map to none in v1: they
# expose no chat content and no capability word exists for them.
CALL_CAP = {
    ("rf", "on_sample"): "rf-feed",
    ("rf", "noise_floor"): "rf-feed",
    ("rf", "stats"): "rf-feed",
    ("rf", "on_packet"): "packets",
    ("mesh", "send_chat"): "send",
    ("mesh", "on_chat"): "listen",
    # API 2 (ALPR spec 4.2 + the host datapack/store extensions):
    # every map.* call rides the map-layer capability.
    ("map", "layers"): "map-layer",
    ("map", "set_visible"): "map-layer",
    ("map", "set_points"): "map-layer",
    ("map", "on_callout"): "map-layer",
    ("map", "on_packs_changed"): "map-layer",
    ("map", "focus"): "map-layer",
    ("map", "datapacks"): "map-layer",
    ("map", "download_pack"): "map-layer",
    ("map", "open_packs"): "map-layer",
    ("map", "my_fix"): "map-layer",
    ("map", "mutes"): "map-layer",
    ("map", "set_muted"): "map-layer",
    ("map", "marks"): "map-layer",
    ("map", "add_mark"): "map-layer",
    ("map", "del_mark"): "map-layer",
    ("map", "share_text"): "map-layer",
    ("map", "log"): "map-layer",
    ("alert", "on_approach"): "alerts",
    ("alert", "log"): "alerts",
    # API 2 (0.9.58, ALPR spec 6.3): the shipped alert namespace.
    ("alert", "register"): "alerts",
    ("alert", "unregister"): "alerts",
    ("alert", "state"): "alerts",
    ("alert", "on_alert"): "alerts",
    ("alert", "mute"): "alerts",
    ("alert", "unmute"): "alerts",
    ("alert", "mutes"): "alerts",
    ("alert", "open_settings"): "alerts",
    ("ble", "on_sighting"): "ble-scan",
    ("ble", "start"): "ble-scan",
    ("ble", "stop"): "ble-scan",
}
NS_DEFAULT_CAP = {
    "rf": "rf-feed", "pos": "position", "node": "nodes",
    "sensors": "sensors", "store": "storage",
    "map": "map-layer", "alert": "alerts", "ble": "ble-scan",
    "mesh": None, "ui": None, "time": None, "log": None,
}
HOST_NAMESPACES = set(NS_DEFAULT_CAP)


class Report:
    def __init__(self, label):
        self.label = label
        self.lines = []
        self.fails = 0
        self.warns = 0

    def ok(self, msg):
        self.lines.append("  PASS  " + msg)

    def fail(self, msg):
        self.fails += 1
        self.lines.append("  FAIL  " + msg)

    def warn(self, msg):
        self.warns += 1
        self.lines.append("  WARN  " + msg)

    def info(self, msg):
        self.lines.append("        " + msg)

    def render(self):
        out = ["== " + self.label]
        out += self.lines
        out.append("  -> %s (%d fail, %d warn)"
                   % ("OK" if self.fails == 0 else "FAILED",
                      self.fails, self.warns))
        return "\n".join(out)


# --- Lua source handling -------------------------------------------------

def strip_lua(src):
    """Replace comments and string contents with spaces (newlines kept),
    so token scans cannot false-positive on prose. Best-effort lexer."""
    out = list(src)
    i, n = 0, len(src)

    def blank(a, b):
        for k in range(a, min(b, n)):
            if out[k] != "\n":
                out[k] = " "

    while i < n:
        if src.startswith("--", i):
            # long comment --[[ ... ]] / --[==[ ... ]==]
            m = re.match(r"--\[(=*)\[", src[i:])
            if m:
                close = "]" + m.group(1) + "]"
                j = src.find(close, i + m.end())
                j = n if j < 0 else j + len(close)
                blank(i, j)
                i = j
            else:
                j = src.find("\n", i)
                j = n if j < 0 else j
                blank(i, j)
                i = j
        elif src[i] in "\"'":
            q = src[i]
            j = i + 1
            while j < n:
                if src[j] == "\\":
                    j += 2
                    continue
                if src[j] == q or src[j] == "\n":
                    break
                j += 1
            blank(i + 1, j)  # keep the quotes, blank the contents
            i = j + 1 if j < n and src[j] == q else j
        elif src.startswith("[[", i) or re.match(r"\[(=*)\[", src[i:]):
            m = re.match(r"\[(=*)\[", src[i:])
            close = "]" + m.group(1) + "]"
            j = src.find(close, i + m.end())
            j = n if j < 0 else j + len(close)
            blank(i, j)
            i = j
        else:
            i += 1
    return "".join(out)


def used_capabilities(lua_src):
    """Scan (comment-stripped) Lua for host namespace calls and map them
    to the capability set they imply (APPS.md 10.3)."""
    code = strip_lua(lua_src)
    caps = set()
    calls = set()
    for ns, fn in re.findall(r"\b([a-z]+)\s*\.\s*([A-Za-z_][A-Za-z0-9_]*)", code):
        if ns not in HOST_NAMESPACES:
            continue
        calls.add(ns + "." + fn)
        cap = CALL_CAP.get((ns, fn), NS_DEFAULT_CAP[ns])
        if cap:
            caps.add(cap)
    return caps, calls


def lint_lua(rep, label, lua_src):
    """Subset lint (APPS.md 5.1) + banned globals (Part 6). Best-effort
    static scan on the stripped source."""
    code = strip_lua(lua_src)
    if lua_src.startswith("\x1bLua"):
        rep.fail("%s: Lua bytecode is rejected (source only, APPS.md 3.1)" % label)
        return
    if "\x00" in lua_src:
        rep.fail("%s: NUL byte present -- not plain Lua source" % label)
        return
    bad = 0
    for pat, what in [
        (r"\bos\s*[.:]", "os library (not opened in the sandbox)"),
        (r"\bio\s*[.:]", "io library (not opened in the sandbox)"),
        (r"\bdofile\b", "dofile (no code loading)"),
        (r"\bloadfile\b", "loadfile (no code loading)"),
        (r"\bloadstring\b", "loadstring (no code loading)"),
        (r"\bload\s*\(", "load( (no code loading)"),
        (r"\bpackage\s*[.:]", "package library (no module system access)"),
        (r"\bdebug\s*[.:]", "debug library (not part of the opened surface)"),
        (r"\bgoto\b", "goto (outside the common subset)"),
        (r"::[A-Za-z_]", "goto label (outside the common subset)"),
        (r"(?<![/\w])//(?![/])", "integer division // (outside the common subset)"),
        (r"<<|>>", "bitwise shift (outside the common subset)"),
        (r"(?<![~<>=&])&(?![&])", "bitwise & (outside the common subset)"),
        (r"(?<![~|])\|(?![|])", "bitwise | (outside the common subset)"),
        (r"~(?![=])", "bitwise ~ (outside the common subset)"),
    ]:
        if re.search(pat, code):
            bad += 1
            rep.fail("%s: banned/out-of-subset construct: %s" % (label, what))
    if bad == 0:
        rep.ok("%s: subset lint + banned-global scan clean" % label)
    # require: allowed only for sibling modules shipped in the package.
    reqs = []
    no_comments = re.sub(r"--[^\n]*", "", lua_src)
    for m in re.finditer(r"""\brequire\s*\(?\s*["']([^"']+)["']""", no_comments):
        reqs.append(m.group(1))
    return reqs


# --- Manifest ------------------------------------------------------------

MANIFEST_STR_FIELDS = ["name", "category", "tagline", "description", "author"]


def check_manifest(rep, manifest, entry_names):
    """Validate a parsed manifest dict. entry_names = set of package paths.
    Returns the manifest unchanged for reuse, or None on schema failure."""
    if not isinstance(manifest, dict):
        rep.fail("manifest.json is not a JSON object")
        return None
    ok = True

    mid = manifest.get("id")
    if not isinstance(mid, str) or not ID_RE.match(mid) or len(mid) > 32:
        rep.fail("id %r: must match [a-z0-9][a-z0-9-]* and be <= 32 chars" % (mid,))
        ok = False
    else:
        rep.ok("id %r well-formed" % mid)

    ver = manifest.get("version")
    if not isinstance(ver, str) or not VERSION_RE.match(ver):
        rep.fail("version %r: must be MAJOR.MINOR.PATCH" % (ver,))
        ok = False
    else:
        rep.ok("version %s well-formed" % ver)

    for f in MANIFEST_STR_FIELDS:
        v = manifest.get(f)
        if not isinstance(v, str) or not v.strip():
            rep.fail("manifest field %r must be a non-empty string" % f)
            ok = False
    if ok:
        rep.ok("descriptive fields present (name/category/tagline/description/author)")

    api = manifest.get("api")
    if not isinstance(api, dict) or not isinstance(api.get("min"), int) \
            or not isinstance(api.get("max"), int):
        rep.fail("api must be an object {min: int, max: int}")
        ok = False
    elif api["min"] < 1 or api["max"] > API_LEVEL_KNOWN or api["min"] > api["max"]:
        rep.fail("api range %s outside the known range (host level is %d)"
                 % (api, API_LEVEL_KNOWN))
        ok = False
    else:
        rep.ok("api range {min:%d, max:%d} within the known range"
               % (api["min"], api["max"]))

    plats = manifest.get("platforms")
    if not isinstance(plats, list) or not plats \
            or not set(plats) <= PLATFORMS:
        rep.fail("platforms %r: non-empty subset of %s required"
                 % (plats, sorted(PLATFORMS)))
        ok = False
    else:
        rep.ok("platforms %s" % (plats,))

    caps = manifest.get("capabilities")
    if not isinstance(caps, list) or any(not isinstance(c, str) for c in caps):
        rep.fail("capabilities must be a list of strings")
        ok = False
        caps = []
    else:
        bad = [c for c in caps if c not in CAP_VOCAB]
        if bad:
            rep.fail("capabilities outside the APPS.md 10.3 vocabulary: %s" % bad)
            ok = False
        else:
            rep.ok("capabilities %s all in vocabulary" % (caps,))

    entry = manifest.get("entry", "main.lua")
    if not isinstance(entry, str) or entry not in entry_names:
        rep.fail("entry %r not found at package root" % (entry,))
        ok = False
    else:
        rep.ok("entry point %r present" % entry)

    widget = manifest.get("widget")
    if widget is not None:
        if not isinstance(widget, dict) or not isinstance(widget.get("kind"), str) \
                or not isinstance(widget.get("title"), str):
            rep.fail("widget declaration must be {kind: str, title: str}")
            ok = False
        else:
            rep.ok("widget declared: kind=%r title=%r"
                   % (widget["kind"], widget["title"]))

    # API 2 (ALPR spec 4.3): map_layers blocks. Structure + the
    # capability cross-check live here; source-usage cross-checks
    # live in cross_check_caps.
    layers = manifest.get("map_layers")
    if layers is not None:
        if not isinstance(layers, list) or \
                any(not isinstance(l, dict) for l in layers):
            rep.fail("map_layers must be a list of objects")
            ok = False
            layers = []
        seen_ids = set()
        for l in layers:
            lid = l.get("id")
            if not isinstance(lid, str) or not ID_RE.match(lid):
                rep.fail("map_layers: layer id %r must match "
                         "[a-z0-9][a-z0-9-]*" % (lid,))
                ok = False
                continue
            if lid in seen_ids:
                rep.fail("map_layers: duplicate layer id %r" % lid)
                ok = False
            seen_ids.add(lid)
            if not isinstance(l.get("title"), str) or not l["title"].strip():
                rep.fail("map_layers %r: title must be a non-empty string" % lid)
                ok = False
            glyph = l.get("glyph", "dot")
            if glyph not in GLYPH_VOCAB:
                rep.fail("map_layers %r: glyph %r outside the vocabulary %s"
                         % (lid, glyph, sorted(GLYPH_VOCAB)))
                ok = False
            data = l.get("data", "inline")
            if data != "inline" and not (
                    isinstance(data, str)
                    and data.startswith("datapack:")
                    and ID_RE.match(data[len("datapack:"):])):
                rep.fail("map_layers %r: data %r must be \"inline\" or "
                         "\"datapack:<family>\"" % (lid, data))
                ok = False
            callout = l.get("callout", [])
            if not isinstance(callout, list) or \
                    any(not isinstance(x, str) for x in callout):
                rep.fail("map_layers %r: callout must be a list of field "
                         "names" % lid)
                ok = False
            actions = l.get("actions", [])
            if not isinstance(actions, list) or \
                    not set(actions) <= LAYER_ACTIONS:
                rep.fail("map_layers %r: actions %r outside the vocabulary "
                         "%s" % (lid, actions, sorted(LAYER_ACTIONS)))
                ok = False
        if ok and layers:
            rep.ok("map_layers %s well-formed" % sorted(seen_ids))
        if layers and "map-layer" not in caps:
            # ALPR spec 17 B6: layers without the capability fail.
            rep.fail("map_layers declared without the 'map-layer' "
                     "capability (ALPR spec 4.3)")
            ok = False

    # API 2 (ALPR spec 6.3): the alerts declaration block. It is
    # the static half of a proximity registration, so it and the
    # 'alerts' capability stand or fall together: a block without
    # the capability would register silently, and the capability
    # without a block has no point source to evaluate.
    alerts = manifest.get("alerts")
    if alerts is not None:
        if not isinstance(alerts, dict):
            rep.fail("alerts must be an object")
            ok = False
            alerts = {}
        if alerts.get("service") != "proximity":
            rep.fail("alerts.service %r must be \"proximity\""
                     % (alerts.get("service"),))
            ok = False
        pts = alerts.get("points")
        if not (isinstance(pts, str) and pts.startswith("datapack:")
                and ID_RE.match(pts[len("datapack:"):])):
            rep.fail("alerts.points %r must be \"datapack:<family>\""
                     % (pts,))
            ok = False
        copy = alerts.get("copy")
        if copy is not None and (not isinstance(copy, str)
                                 or not copy.strip()):
            rep.fail("alerts.copy must be a non-empty string")
            ok = False
        if ok and alerts:
            rep.ok("alerts declaration well-formed (service=proximity, "
                   "points=%s)" % (pts,))
        if alerts and "alerts" not in caps:
            rep.fail("alerts declared without the 'alerts' "
                     "capability (ALPR spec 6.3)")
            ok = False
    if "alerts" in caps and alerts is None:
        rep.fail("'alerts' capability declared without an alerts "
                 "declaration block (ALPR spec 6.3)")
        ok = False
    return manifest if ok else None


def check_png_icon(rep, data):
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
        rep.fail("icon.png is not a PNG")
        return
    w, h = struct.unpack(">II", data[16:24])
    if w > ICON_MAX or h > ICON_MAX:
        rep.fail("icon.png is %dx%d -- max is %dx%d" % (w, h, ICON_MAX, ICON_MAX))
    else:
        rep.ok("icon.png %dx%d within %dx%d" % (w, h, ICON_MAX, ICON_MAX))


def cross_check_caps(rep, manifest, lua_src, label):
    declared = set(manifest.get("capabilities") or [])
    used, calls = used_capabilities(lua_src)
    if used - declared:
        rep.fail("%s: source uses capabilities not declared: %s (calls: %s)"
                 % (label, sorted(used - declared),
                    sorted(c for c in calls)))
    if declared - used:
        rep.fail("%s: manifest declares capabilities the source never uses: %s"
                 % (label, sorted(declared - used)))
    if used == declared:
        rep.ok("%s: declared capabilities match source usage %s"
               % (label, sorted(used)))
    # ALPR spec 4.3: a map-layer app with no declared layers earns
    # its layer surface only by feeding one inline via set_points.
    if "map-layer" in declared and not manifest.get("map_layers") \
            and "map.set_points" not in calls:
        rep.warn("%s: 'map-layer' declared with no map_layers and no "
                 "map.set_points use — the layer surface is empty" % label)


def check_package_contents(rep, files):
    """files: dict of package-relative path -> bytes. Shared by zip and
    directory modes. Returns parsed manifest or None."""
    names = set(files)
    for name in sorted(names):
        parts = name.split("/")
        if name.startswith("/") or ".." in parts or "\\" in name:
            rep.fail("unsafe package path: %r" % name)
            return None
        ext = Path(name).suffix.lower()
        if ext in EXECUTABLE_EXTS:
            rep.fail("native/executable content forbidden (APPS.md N6): %r" % name)
            return None
        if ext == ".lua" and "/" in name:
            rep.fail("Lua outside the package root is never executed: %r" % name)
            return None
    if "manifest.json" not in names:
        rep.fail("manifest.json missing (required, APPS.md 3.1)")
        return None
    try:
        manifest = json.loads(files["manifest.json"].decode("utf-8"))
    except Exception as e:
        rep.fail("manifest.json does not parse: %s" % e)
        return None
    manifest = check_manifest(rep, manifest, names)
    if manifest is None:
        return None
    entry = manifest.get("entry", "main.lua")
    lua_src = files[entry].decode("utf-8", errors="replace")
    reqs = lint_lua(rep, entry, lua_src)
    for mod in reqs or []:
        if (mod.replace(".", "/") + ".lua") not in names \
                and (mod + ".lua") not in names:
            rep.fail("require %r: module not shipped as a sibling file" % mod)
    cross_check_caps(rep, manifest, lua_src, entry)
    if "icon.png" in names:
        check_png_icon(rep, files["icon.png"])
    return manifest


# --- Package loading ------------------------------------------------------

def validate_zip(path):
    rep = Report("package %s" % path)
    data = path.read_bytes()
    size = len(data)
    sha = hashlib.sha256(data).hexdigest()
    info = {"size": size, "sha256": sha, "manifest": None}
    rep.info("size %d bytes, sha256 %s" % (size, sha))
    if size > HARD_SIZE_CAP:
        rep.fail("package size %d exceeds the 1 MB hard cap (APPS.md 3.2)" % size)
    elif size > TYPICAL_SIZE:
        rep.warn("package size %d over the 256 KB typical guidance" % size)
    else:
        rep.ok("package size %d within the 1 MB hard cap" % size)
    try:
        zf = zipfile.ZipFile(path)
    except zipfile.BadZipFile as e:
        rep.fail("not a readable zip: %s" % e)
        return rep, info
    files = {}
    for zi in zf.infolist():
        if zi.is_dir():
            continue
        mode = (zi.external_attr >> 16) & 0o170000
        if mode == 0o120000:
            rep.fail("symlink entries are forbidden (APPS.md 3.1): %r" % zi.filename)
        if zi.flag_bits & 0x1:
            rep.fail("encrypted entries are not accepted: %r" % zi.filename)
        files[zi.filename] = zf.read(zi.filename)
    if rep.fails == 0:
        rep.ok("zip structure: %d files, no symlinks/encryption" % len(files))
    info["manifest"] = check_package_contents(rep, files)
    info["ok"] = rep.fails == 0 and info["manifest"] is not None
    return rep, info


def validate_dir(path):
    rep = Report("directory %s" % path)
    files = {}
    for p in sorted(path.rglob("*")):
        if p.is_file():
            files[p.relative_to(path).as_posix()] = p.read_bytes()
    rep.info("%d files (sha256/size n/a until built into a .oapp)" % len(files))
    manifest = check_package_contents(rep, files)
    info = {"size": None, "sha256": None, "manifest": manifest,
            "ok": rep.fails == 0 and manifest is not None}
    return rep, info


def build_oapp(srcdir, outpath):
    """Deterministic zip: fixed timestamps and entry order so the same
    source always produces the same sha256."""
    entries = []
    for p in sorted(srcdir.rglob("*")):
        if p.is_file():
            entries.append(p.relative_to(srcdir).as_posix())
    entries.sort(key=lambda n: (n != "manifest.json", n))
    with zipfile.ZipFile(outpath, "w", zipfile.ZIP_DEFLATED) as zf:
        for name in entries:
            zi = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            zf.writestr(zi, (srcdir / name).read_bytes())
    return outpath


# --- Catalog --------------------------------------------------------------

CATALOG_FIELDS_FROM_MANIFEST = ["id", "name", "version", "api", "platforms",
                                "category", "tagline", "description",
                                "author", "capabilities", "map_layers",
                                "alerts"]


def catalog_entry(manifest, pkg_relpath, size, sha, updated):
    entry = {f: manifest[f] for f in CATALOG_FIELDS_FROM_MANIFEST
             if f in manifest}
    entry["size"] = size
    entry["sha256"] = sha
    entry["package"] = pkg_relpath
    # Alias for app 0.9.9, whose store reads "pkg" (Expansions.kt);
    # "package" is canonical (the deck reads it). Keep both keys
    # until every shipped client reads "package".
    entry["pkg"] = pkg_relpath
    entry["icon"] = "icons/%s.svg" % entry["id"]
    entry["updated"] = updated
    return entry


def datapack_entry(pack_path):
    """One catalog datapacks entry (ALPR spec 3.3) for a .oalpr file.
    Metadata comes from the pack's .info.json sidecar when present
    (the pack builder's catalog fragment), else from pack.json
    inside the zip. size/sha256 are always computed from the bytes.
    Returns None when the pack cannot be identified."""
    data = pack_path.read_bytes()
    entry = {
        "kind": "datapack",
        "package": "packs/" + pack_path.name,
        "size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }
    sidecar = pack_path.with_suffix(pack_path.suffix + ".info.json")
    meta = None
    if sidecar.exists():
        try:
            meta = json.loads(sidecar.read_text())
        except Exception:
            meta = None
    if meta is None:
        try:
            with zipfile.ZipFile(pack_path) as zf:
                meta = json.loads(zf.read("pack.json"))
            meta = {"id": meta.get("id"),
                    "name": "ALPR Cameras — " + meta.get("region", ""),
                    "version": meta.get("sourceSnapshot"),
                    "cameras": meta.get("cameras"),
                    "updated": meta.get("sourceSnapshot")}
        except Exception:
            return None
    for f in ("id", "name", "version", "cameras", "license",
              "attribution", "updated"):
        if meta.get(f) is not None:
            entry[f] = meta[f]
    if not entry.get("id") or not entry.get("version"):
        return None
    return entry


def emit_catalog(pkg_dir):
    today = datetime.now(timezone.utc).strftime("%Y-%m-%d")
    stamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    entries, reports, all_ok = [], [], True
    for pkg in sorted(pkg_dir.glob("*.oapp")):
        rep, info = validate_zip(pkg)
        reports.append(rep)
        if not info.get("ok"):
            all_ok = False
            continue
        entries.append(catalog_entry(info["manifest"],
                                     "pkg/" + pkg.name,
                                     info["size"], info["sha256"], today))
    entries.sort(key=lambda e: e["id"])
    # ALPR spec 3.3: the datapacks section, from the packs/ sibling
    # of the pkg dir (the site tree's apps/packs/).
    packs = []
    packs_dir = pkg_dir.parent / "packs"
    if packs_dir.is_dir():
        for pack in sorted(packs_dir.glob("*.oalpr")):
            e = datapack_entry(pack)
            if e is None:
                rep = Report("datapack %s" % pack.name)
                rep.fail("could not identify pack (no sidecar, "
                         "unreadable pack.json)")
                reports.append(rep)
                all_ok = False
                continue
            packs.append(e)
    packs.sort(key=lambda e: e["id"])
    catalog = {"catalog": 1, "generated": stamp, "apps": entries,
               "datapacks": packs}
    return catalog, reports, all_ok


def check_catalog(apps_dir):
    rep = Report("catalog %s" % (apps_dir / "catalog.json"))
    try:
        catalog = json.loads((apps_dir / "catalog.json").read_text())
    except Exception as e:
        rep.fail("catalog.json does not parse: %s" % e)
        return rep
    if catalog.get("catalog") != 1:
        rep.fail("catalog schema version %r != 1" % (catalog.get("catalog"),))
    ids = [a.get("id") for a in catalog.get("apps", [])]
    if len(ids) != len(set(ids)):
        rep.fail("duplicate app ids in catalog: %s" % ids)
    for entry in catalog.get("apps", []):
        pkg_path = apps_dir / entry.get("package", "")
        if not pkg_path.exists():
            rep.fail("%s: package %r missing" % (entry.get("id"), entry.get("package")))
            continue
        sub, info = validate_zip(pkg_path)
        rep.lines += ["  -- %s" % entry.get("id")] + sub.lines
        rep.fails += sub.fails
        rep.warns += sub.warns
        if info["size"] != entry.get("size"):
            rep.fail("%s: catalog size %r != actual %d"
                     % (entry["id"], entry.get("size"), info["size"]))
        if info["sha256"] != entry.get("sha256"):
            rep.fail("%s: catalog sha256 does not match the package bytes"
                     % entry["id"])
        m = info["manifest"] or {}
        for f in CATALOG_FIELDS_FROM_MANIFEST:
            if f in entry and m.get(f) != entry.get(f):
                rep.fail("%s: catalog field %r disagrees with the package manifest"
                         % (entry["id"], f))
        if info.get("ok"):
            rep.ok("%s: catalog entry matches package (size, sha256, manifest)"
                   % entry["id"])
    # ALPR spec 3.3: the datapacks section verifies like the apps —
    # the file exists at its package path and size/sha256 match the
    # bytes (a mismatch refuses the pack whole on the host, 17 B4).
    packs = catalog.get("datapacks", [])
    pids = [p.get("id") for p in packs]
    if len(pids) != len(set(pids)):
        rep.fail("duplicate datapack ids in catalog: %s" % pids)
    for p in packs:
        pid = p.get("id")
        for f in ("id", "kind", "name", "version", "package",
                  "size", "sha256"):
            if p.get(f) in (None, ""):
                rep.fail("datapack %s: required field %r missing" % (pid, f))
        if p.get("kind") != "datapack":
            rep.fail("datapack %s: kind %r != 'datapack'" % (pid, p.get("kind")))
        pkg_path = apps_dir / p.get("package", "")
        if not pkg_path.exists():
            rep.fail("datapack %s: package %r missing" % (pid, p.get("package")))
            continue
        data = pkg_path.read_bytes()
        if len(data) != p.get("size"):
            rep.fail("datapack %s: catalog size %r != actual %d"
                     % (pid, p.get("size"), len(data)))
        if hashlib.sha256(data).hexdigest() != p.get("sha256"):
            rep.fail("datapack %s: catalog sha256 does not match the "
                     "pack bytes" % pid)
        try:
            with zipfile.ZipFile(pkg_path) as zf:
                names = set(zf.namelist())
                meta = json.loads(zf.read("pack.json"))
            if meta.get("id") != pid:
                rep.fail("datapack %s: pack.json id %r disagrees"
                         % (pid, meta.get("id")))
            if "ATTRIBUTION.txt" not in names or \
                    "overview.json" not in names:
                rep.fail("datapack %s: pack is missing ATTRIBUTION.txt "
                         "or overview.json" % pid)
            if not any(n.startswith("tiles/") for n in names):
                rep.fail("datapack %s: pack has no tiles/" % pid)
        except Exception as e:
            rep.fail("datapack %s: unreadable pack: %s" % (pid, e))
        rep.ok("datapack %s: catalog entry matches pack (size, sha256, "
               "structure)" % pid)
    return rep


# --- Main -------------------------------------------------------------------

def main(argv):
    args = argv[1:]
    if not args:
        print(__doc__)
        return 2
    reports = []
    failed = False

    if args[0] == "--build":
        if len(args) < 4 or args[2] != "-o":
            print("usage: --build <srcdir> -o <file.oapp>")
            return 2
        out = build_oapp(Path(args[1]), Path(args[3]))
        print("built %s" % out)
        rep, info = validate_zip(out)
        reports.append(rep)
        failed = not info.get("ok")
    elif args[0] == "--emit-catalog":
        pkg_dir = Path(args[1])
        out_path = None
        if "-o" in args:
            out_path = Path(args[args.index("-o") + 1])
        catalog, reps, all_ok = emit_catalog(pkg_dir)
        reports += reps
        if not all_ok:
            failed = True
            print("catalog NOT written: at least one package failed validation")
        else:
            text = json.dumps(catalog, indent=2) + "\n"
            if out_path:
                out_path.write_text(text)
                print("wrote %s (%d apps)" % (out_path, len(catalog["apps"])))
            else:
                print(text)
    elif args[0] == "--check-catalog":
        rep = check_catalog(Path(args[1]))
        reports.append(rep)
        failed = rep.fails > 0
    else:
        for a in args:
            p = Path(a)
            if p.is_dir():
                rep, info = validate_dir(p)
            elif p.is_file():
                rep, info = validate_zip(p)
            else:
                print("no such path: %s" % p)
                return 2
            reports.append(rep)
            failed = failed or not info.get("ok")

    for rep in reports:
        print(rep.render())
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
