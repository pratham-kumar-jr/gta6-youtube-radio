#!/bin/sh
# Proves that every address the fused payload uses in the game sits in a range that
# VI-Patch's own cave map reports as FREE, so ytradio.elf and a separately installed
# VI-Patch payload never overwrite each other.
#
# Run from payload/: sh src/asm/check_coexist.sh
#
# It reads the free ranges from VI-Patch's check_caves.py --report (the authoritative
# source, generated from its caves.map) and checks each region this payload claims.
set -eu
cd "$(dirname "$0")"
VI_PATCH="${VI_PATCH:-$HOME/.hermes/profiles/dev/cache/scratch/vi-patch/src}"
# Accept either the VI-Patch checkout or its src/ directory.
if [ -f "$VI_PATCH/src/check_caves.py" ]; then VI_PATCH="$VI_PATCH/src"; fi

if [ ! -f "$VI_PATCH/check_caves.py" ]; then
    echo "  VI-Patch checkout not found at $VI_PATCH (set VI_PATCH=...), skipped"
    exit 0
fi

python3 - "$VI_PATCH" <<'PY'
import re, subprocess, sys, pathlib

vi = pathlib.Path(sys.argv[1])
rep = subprocess.run([sys.executable, "check_caves.py", "--report"], cwd=vi,
                     capture_output=True, text=True)
if rep.returncode != 0:
    sys.exit("check_caves.py failed: " + rep.stderr.strip())

# zone -> [(start, end)] from the report's "free 0x..0x.. N B" lines
free = {}
zone = None
for line in rep.stdout.splitlines():
    m = re.match(r"^(\w+):", line)
    if m:
        zone = m.group(1)
        free[zone] = []
        continue
    m = re.match(r"\s+free\s+0x([0-9a-f]+)\.\.0x([0-9a-f]+)", line)
    if m and zone:
        free[zone].append((int(m.group(1), 16), int(m.group(2), 16)))

# What the fused payload claims. Keep in step with src/asm/addrs.inc.
claims = [
    ("text", "radio-off cave",    0x8F6B3C0, 63),
    ("text", "silent-skip cave",  0x8F6B400, 50),
    ("text", "name-capture cave", 0x8F6B500, 179),
    ("bss",  "request/state",     0xE7C5700, 0x40),
    ("bss",  "capture result",    0xE7C5780, 0x80),
    ("bss",  "name buffer",       0xE7C5900, 128),
]

bad = 0
for zone, name, start, size in claims:
    end = start + size
    ok = any(lo <= start and end <= hi for lo, hi in free.get(zone, []))
    span = next((f"0x{lo:x}..0x{hi:x}" for lo, hi in free.get(zone, []) if lo <= start and end <= hi), "-")
    print("  %s %-18s 0x%x..0x%x (%d B) free %s" % ("OK  " if ok else "FAIL", name, start, end, size, span))
    if not ok:
        bad = 1

# Sites we hook are stock game code, not cave space: they must NOT be in a cave range,
# and they must be the addresses GTA6-FM/VI-Patch both patch.
sites = [
    ("radio-off site",   0x840F896, 7),
    ("silent-skip site", 0x669FC2A, 8),
    ("name-capture site",0x1F6B340, 8),
]
for name, start, size in sites:
    inside = any(lo <= start < hi for z in free for lo, hi in free[z])
    print("  %s %-18s 0x%x (%d B) %s" % ("OK  " if not inside else "WARN", name, start, size,
                                          "" if not inside else "inside a free cave range?"))
    if inside:
        bad = 1

# The clone page is deliberately NOT in this list: 0x670 + 0x400 needs 2672 contiguous
# bytes and the largest free bss gap is 2352, so it is never relocated into cave space.
# The fused payload clones onto 0xE7C6000 (shared, as GTA6-FM and VI-Patch both do) only
# when VI-Patch's Custom radio is off, and hijacks a station in place when it is on.

if bad:
    sys.exit("the fused address map does not fit VI-Patch's free ranges")
print("  every address fits: ytradio.elf coexists with VI-Patch")
PY
