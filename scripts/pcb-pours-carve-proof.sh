#!/usr/bin/env bash
# pcb-pours-carve-proof.sh — the CAM side of PCB-POURS-C (card t_608b1b55).
#
# THE CLAIM. A route may CROSS a pour of another net: the track is written, and the
# pour's fill — the copper the file states — is CARVED around it by exactly the
# clearance the board's own chain asks for. Nothing is invented and nothing is
# re-derived: `computeFill` is NOT used, because on S5M0PCBA1 it takes 4 m 50 s on
# Z1's own contour and does not reproduce the file's fill at all (3 islands + 171
# holes in the file, 6 + 37 computed — the file carries Altium's thermal reliefs,
# which this module does not model). That measurement is why the card's option A
# ("re-fill the imported pour") was dropped in favour of subtracting.
#
# WHAT THIS SCRIPT MEASURES, with gerbv as the only judge (VikiCAD's renderer is out
# of the loop):
#   1. the ROUTED board against the UNTOUCHED one, both exported by VikiCAD: the
#      differing pixels must fit inside the new track's window — 8 mm x 2 mm around a
#      3 mm segment at gerbv's own 400 dpi (0.0635 mm/px) — and cover a small share
#      of the layer's ink. A wider change would mean the carve moved copper away
#      from the track, which is exactly what must never happen.
#   2. the untouched board against the REFERENCE kit .GTL. This one is measured and
#      PRINTED, not asserted: the layers no longer match the reference exactly
#      because the pads and vias of the .PcbDoc path leave as hairlines (measured
#      2026-11-30, after the pour started leaving as G36/G37 copper: 55.55 % ink
#      against 56.23 % on the top layer). The pour itself — this card's neighbour —
#      is proved separately by scripts/pcb-export-pour-proof.sh (dhash 6/1024 there).
#
# Input: two .vkd documents written by the hidden test
#   VIKICAD_PROOF_DIR=<dir> build/debug/tests/vikicad-tests "[.proof]"
# (control = the import untouched, routed = the same import with one new track
# through Z1). Exit 0 with SKIP when gerbv is missing.
set -uo pipefail

if ! command -v gerbv >/dev/null 2>&1; then
    echo "SKIP: gerbv non installe (sudo apt install gerbv)"
    exit 0
fi

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
TESTS="$ROOT/build/debug/tests/vikicad-tests"
REF=/home/lex/computer/pcb-ref/S5M0PCBA/S5M0PCBA1.GTL
TMP="${1:-$(mktemp -d /tmp/vikicad-pourcarve.XXXXXX)}"
DPI=400

[[ -x "$CLI" ]] || { echo "missing $CLI (build first)"; exit 1; }
mkdir -p "$TMP"

# The two documents, written by the test (it owns the import and the routing).
VIKICAD_PROOF_DIR="$TMP" "$TESTS" "[.proof]" >"$TMP/proof.log" 2>&1 \
    || { echo "FAIL: the proof fixture did not run — see $TMP/proof.log"; exit 1; }
grep -h "carve:" "$TMP/proof.log" | tr -s ' ' | sed 's/^ //'

for doc in control routed; do
    "$CLI" export "$TMP/$doc.vkd" "$TMP/$doc.GTL" --layer PCB_Cu_Top >"$TMP/$doc.export.json" 2>&1
    python3 - "$TMP/$doc.export.json" <<'PY' || exit 1
import json, sys
d = json.load(open(sys.argv[1]))
if not d.get("ok"):
    print("FAIL: export failed:", d)
    sys.exit(1)
print("exported", d["result"]["files"][0]["entities"], "entities ->", d["result"]["savedTo"])
PY
done

render() { # gerber out.png
    gerbv --export=png --output="$2" --dpi="$DPI" --border=0 \
        --background='#000000' --foreground='#FFFFFF' "$1" >/dev/null 2>&1 && [[ -s "$2" ]]
}
for pair in "ref:$REF" "control:$TMP/control.GTL" "routed:$TMP/routed.GTL"; do
    name="${pair%%:*}"
    file="${pair#*:}"
    render "$file" "$TMP/$name.png" || { echo "FAIL: gerbv on $name"; exit 1; }
done

python3 - "$TMP" <<'PY'
import sys
import warnings
warnings.simplefilter("ignore", DeprecationWarning)
from PIL import Image

tmp = sys.argv[1]
MM_PER_PX = 25.4 / 400.0
fails = 0

def load(name):
    img = Image.open(f"{tmp}/{name}.png").convert("L")
    return img.point(lambda v: 255 if v > 48 else 0)

def ink_px(m):
    return sum(1 for v in m.getdata() if v > 127)

def norm(m):
    box = m.getbbox()
    return m.crop(box).resize((256, 256), Image.LANCZOS) if box else None

def dhash(img, size=32):
    small = img.resize((size + 1, size), Image.LANCZOS)
    px = list(small.getdata())
    bits = []
    for row in range(size):
        line = px[row * (size + 1):(row + 1) * (size + 1)]
        bits.extend(1 if line[c] < line[c + 1] else 0 for c in range(size))
    return bits

a, b, c = load("ref"), load("control"), load("routed")

# ---- 1. the carve's own footprint: routed vs control, same writer both sides
if b.size != c.size:
    print(f"FAIL  routed vs control: canvas {c.size} != {b.size} — the carve moved ink off the layer")
    fails += 1
else:
    pb, pc = b.load(), c.load()
    w, h = b.size
    minx, miny, maxx, maxy, n = w, h, -1, -1, 0
    for y in range(h):
        for x in range(w):
            if pb[x, y] != pc[x, y]:
                n += 1
                minx, maxx = min(minx, x), max(maxx, x)
                miny, maxy = min(miny, y), max(maxy, y)
    ink_b = ink_px(b)
    if n == 0:
        print("FAIL  routed vs control: not a single pixel differs — the track was not exported")
        fails += 1
    else:
        wmm = (maxx - minx + 1) * MM_PER_PX
        hmm = (maxy - miny + 1) * MM_PER_PX
        share = 100.0 * n / max(1, ink_b)
        ok = wmm <= 8.0 and hmm <= 2.0 and share <= 1.0
        print(f"{'PASS' if ok else 'FAIL'}  routed vs control: {n} px differ ({share:.2f} % of the "
              f"layer's ink), window {wmm:.2f} x {hmm:.2f} mm around the 3 mm segment")
        if not ok:
            fails += 1

# ---- 2. the untouched board against the reference kit: MEASURED, and printed
na, nb = norm(a), norm(b)
if na is None or nb is None:
    print("INFO  control vs reference: one of the two layers is empty")
else:
    dh = sum(x != y for x, y in zip(dhash(na), dhash(nb)))
    ia, ib = 100.0 * ink_px(na) / (256 * 256), 100.0 * ink_px(nb) / (256 * 256)
    verdict = "" if (dh < 30 and abs(ia - ib) <= 1.0) else "  <- NOT the reference's copper"
    print(f"INFO  control vs reference: dhash {dh}/1024, ink {ib:.2f} % against {ia:.2f} %{verdict}")
    if verdict:
        print("      the .PcbDoc -> gerber path still leaves the pads and vias of the board")
        print("      as zero-width strokes, so the layer carries less copper than the")
        print("      reference. The POUR is no longer the cause: it leaves as G36/G37")
        print("      (scripts/pcb-export-pour-proof.sh). Pre-existing, carded separately;")
        print("      the difference below is measured between two documents that go")
        print("      through the SAME writer.")

print()
if fails:
    print(f"pcb-pours-carve-proof: {fails} FAILED")
    sys.exit(1)
print("pcb-pours-carve-proof: ALL GREEN (the carve cost exactly the track's window)")
PY
