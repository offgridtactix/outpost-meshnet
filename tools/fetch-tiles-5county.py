#!/usr/bin/env python3
"""Fetch OpenTopoMap tiles z11-14 for the 5-county envelope
(Westchester/Rockland/Dutchess/Ulster/Albany). Resumable, throttled.
Output: release/map-tiles-5county/maps/opentopomap/<z>/<x>/<y>.png
"""
import math, os, sys, time, threading, urllib.request, urllib.error
from concurrent.futures import ThreadPoolExecutor

BASE = os.path.expanduser('~/workspace/OUTPOST/release/map-tiles-5county/maps/opentopomap')
LOG = os.path.expanduser('~/workspace/OUTPOST/release/map-tiles-5county/fetch.log')
LAT_MIN, LAT_MAX, LON_MIN, LON_MAX = 40.92, 42.86, -74.76, -73.32
UA = {'User-Agent': 'OutpostTilePack/1.0 (personal beta project; support@offgridtactix.com)'}
lock = threading.RLock()
done = skipped = failed = 0
fail_list = []

def x(lon, z): return int((lon + 180) / 360 * 2**z)
def y(lat, z):
    r = math.radians(lat)
    return int((1 - math.log(math.tan(r) + 1/math.cos(r)) / math.pi) / 2 * 2**z)

def log(msg):
    line = f'{time.strftime("%H:%M:%S")} {msg}'
    with lock:
        with open(LOG, 'a') as f: f.write(line + '\n')
    print(line, flush=True)

def fetch(task):
    global done, skipped, failed
    z, tx, ty = task
    path = f'{BASE}/{z}/{tx}/{ty}.png'
    if os.path.exists(path) and os.path.getsize(path) > 0:
        with lock: skipped += 1
        return
    url = f'https://tile.opentopomap.org/{z}/{tx}/{ty}.png'
    for attempt in range(4):
        try:
            req = urllib.request.Request(url, headers=UA)
            with urllib.request.urlopen(req, timeout=30) as r:
                data = r.read()
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path + '.tmp', 'wb') as f: f.write(data)
            os.rename(path + '.tmp', path)
            with lock:
                done += 1
                if (done + skipped) % 250 == 0:
                    log(f'progress: {done} fetched, {skipped} skipped, {failed} failed')
            return
        except Exception as e:
            if attempt == 3:
                with lock:
                    failed += 1
                    fail_list.append(f'z{z}/{tx}/{ty}: {e}')
                return
            time.sleep(2 * (attempt + 1))


# Single-instance guard: if another fetcher holds the lock, exit quietly.
import fcntl
_lockf = open(os.path.expanduser('~/workspace/OUTPOST/release/map-tiles-5county/fetch.lock'), 'w')
try:
    fcntl.flock(_lockf, fcntl.LOCK_EX | fcntl.LOCK_NB)
except OSError:
    print('another fetcher instance is running; exiting', flush=True)
    sys.exit(0)

tasks = []
for z in (11, 12, 13, 14):
    for tx in range(x(LON_MIN, z), x(LON_MAX, z) + 1):
        for ty in range(y(LAT_MAX, z), y(LAT_MIN, z) + 1):
            tasks.append((z, tx, ty))
log(f'START: {len(tasks)} tiles queued')
with ThreadPoolExecutor(max_workers=8) as ex:
    list(ex.map(fetch, tasks))
log(f'DONE: {done} fetched, {skipped} skipped (already present), {failed} failed')
for f_ in fail_list[:50]:
    log('FAILED ' + f_)
with open(os.path.expanduser('~/workspace/OUTPOST/release/map-tiles-5county/FETCH-DONE'), 'w') as f:
    f.write(f'fetched={done} skipped={skipped} failed={failed}\n')
