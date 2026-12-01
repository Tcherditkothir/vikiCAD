#!/usr/bin/env bash
# pcb-export-pad-proof.sh — the CAM side of PCB-EXPORT-PAD (card t_3800f2bb).
#
# THE CLAIM. The .PcbDoc reader draws a non-round pad as a CLOSED polyline of
# width 0 tagged `pcb.role = pad`, a round pad as a CircleEntity of the same tag
# and a via as a CircleEntity tagged `pcb.role = via`. All three are AREAS. The
# writer used to stroke them: a pad left as its own hairline outline, a via as a
# zero-aperture arc, i.e. as nothing. Measured on S5M0PCBA1, that was 6.58 pt of
# missing copper on the top layer and 6.43 pt on the bottom (the same card that
# fixed the pour left this behind, issue #18 -> #19).
#
# Second half of the same claim, and the reason the whole-layer threshold below
# is reachable at all: the writer only wrote the entities whose DOCUMENT LAYER was
# the exported one. A through pad is one entity drawn on the multi-layer code 74
# (63 of them here) and a via is drawn once, on the layer it starts from (113 of
# them, span 1-32). Both are copper on every copper layer they join — the rule
# pcb/Drc.cpp has always applied (`layerSetFor`) — so the CAM export projects them
# now. Without that, 4 pt of the 6.6 were out of reach by construction.
#
# WHAT THIS SCRIPT MEASURES, with gerbv as the only judge (VikiCAD's renderer is
# out of the loop):
#   1. NOTHING IS DRAWN WITH A ZERO-SIZE APERTURE any more: no `zero-width`
#      warning, nothing skipped, on either copper layer.
#   2. STRUCTURE, object for object: every pad and every via is one filled contour,
#      so our G36 count must equal the reference layer's (G36 + D03 flashes):
#      174 + 297 = 471 on the top copper, 114 + 200 = 314 on the bottom. A pad
#      that falls back to a stroke, or a through pad that misses a layer, moves
#      that count.
#   3. THE WHOLE LAYER, gerbv vs gerbv — the tightened criterion this card owes:
#      dhash < 30/1024 and |ink delta| <= 1 point against the kit's own .GTL/.GBL.
#      The card before this one could only assert a 85 % share of the reference's
#      ink; that is now the strict comparison, pour AND pads AND vias together.
#   4. PCBDRC stays 0 violation on the imported board after the round trip.
#
# Exit 0 with "SKIP" when gerbv or the reference board is absent.
# Pure CLI + gerbv: no GUI, no systemd unit.
set -uo pipefail

if ! command -v gerbv >/dev/null 2>&1; then
    echo "SKIP: gerbv non installe (sudo apt install gerbv)"
    exit 0
fi

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
SRC=/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
KIT=/home/lex/computer/pcb-ref/S5M0PCBA
TMP="$(mktemp -d /tmp/vikicad-exportpad.XXXXXX)"
DPI=400
HASH_MAX=30 # dhash bits out of 1024 — gerbv vs gerbv on the whole layer
INK_MAX=1   # |ink% reference - ink% export| in percent points

[[ -x "$CLI" ]] || { echo "missing $CLI (build first)"; exit 1; }
[[ -f "$SRC" ]] || { echo "SKIP: $SRC absent (reference Altium board)"; exit 0; }
[[ -f "$KIT/S5M0PCBA1.GTL" ]] || { echo "SKIP: kit $KIT absent"; exit 0; }

trap 'rm -rf "$TMP"' EXIT INT TERM

jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }

FAILS=0
record() { # status name detail
    printf '%-4s  %-50s %s\n' "$1" "$2" "${3:-}"
    [[ "$1" == FAIL ]] && FAILS=$((FAILS + 1))
    return 0
}

# ---- 1. the import, untouched, and its two copper layers ---------------------
out="$("$CLI" open "$SRC" --save-as "$TMP/board.vkd" 2>&1)"
if [[ "$(jget "$out" "d['result'].get('dispatch')")" != "pcbdoc" ]]; then
    echo "FAIL: the .PcbDoc did not import: $out"
    exit 1
fi
echo "imported $(jget "$out" "d['result']['entityCount']") entities -> $TMP/board.vkd"

for pair in "GTL:PCB_Cu_Top" "GBL:PCB_Cu_Bottom"; do
    ext="${pair%%:*}"
    layer="${pair#*:}"
    out="$("$CLI" export "$TMP/board.vkd" "$TMP/export.$ext" --layer "$layer" 2>&1)"
    printf '%s' "$out" >"$TMP/export_$ext.json"
    if [[ "$(jget "$out" "d['result']['files'][0]['path']")" != "$TMP/export.$ext" ]]; then
        echo "FAIL: export of $layer failed: $out"
        exit 1
    fi
    skipped="$(jget "$out" "d['result']['files'][0]['skipped']")"
    warn="$(jget "$out" "len([w for w in d['result'].get('warnings',[]) if 'zero-width' in w])")"
    [[ "$skipped" == "0" ]] || record FAIL "export $ext: nothing skipped" "$skipped skipped"
    if [[ "$warn" == "0" ]]; then
        record PASS "export $ext: no zero-size aperture" "0 skipped, no zero-width warning"
    else
        record FAIL "export $ext: no zero-size aperture" "$warn zero-width warning(s)"
    fi
done

# ---- 2. the round trip's DRC ------------------------------------------------
"$CLI" open "$TMP/board.vkd" --exec "PCBDRC" >"$TMP/drc.json" 2>&1
drc="$(python3 - "$TMP/drc.json" <<'PY'
import json, re, sys
raw = open(sys.argv[1], errors='replace').read()
start = raw.find('{')
try:
    d = json.loads(raw[start:]) if start >= 0 else {}
except ValueError:
    print("the CLI's reply is not JSON")
    raise SystemExit
bad = [m for m in d.get("result", {}).get("messages", [])
       if re.search(r"\b[1-9][0-9]* violation", m)]
print("|".join(bad) if bad else "0 violation")
PY
)"
if [[ "$drc" == "0 violation" ]]; then
    record PASS "PCBDRC on the imported board" "0 violation (width + clearance)"
else
    record FAIL "PCBDRC on the imported board" "$drc"
fi

# ---- 3. structure: one filled contour per pad and per via --------------------
counts="$(python3 - "$TMP/export.GTL" "$KIT/S5M0PCBA1.GTL" \
                      "$TMP/export.GBL" "$KIT/S5M0PCBA1.GBL" <<'PY'
import re, sys

def tally(path):
    """(G36 contours, D03 flashes) — the objects the layer paints."""
    g36 = flash = 0
    for line in open(path, errors='ignore'):
        s = line.strip()
        if s.startswith('G36'):
            g36 += 1
        elif 'D03*' in s:
            flash += 1
    return g36, flash

bad = []
detail = []
for ours, ref in ((sys.argv[1], sys.argv[2]), (sys.argv[3], sys.argv[4])):
    a, b = tally(ours), tally(ref)
    # Every pad and every via is one filled contour here, one flash there: the
    # SAME object count. The pour is the same number of contours on both sides.
    detail.append(f"{ours.split('/')[-1].replace('export.', '')}: {a[0]} contours "
                  f"for {b[0] + b[1]} reference objects ({b[0]} areas + {b[1]} flashes)")
    if a[0] != b[0] + b[1]:
        bad.append(detail[-1])
print(("BAD|" + "|".join(bad)) if bad else ("OK|" + "; ".join(detail)))
PY
)"
if [[ "${counts%%|*}" == "OK" ]]; then
    record PASS "a pad and a via are one filled contour each" "${counts#*|}"
else
    record FAIL "a pad and a via are one filled contour each" "${counts#*|}"
fi

# ---- 4. the WHOLE layer, gerbv vs gerbv -------------------------------------
render() { # gerber out.png
    gerbv --export=png --output="$2" --dpi="$DPI" --border=0 \
        --background='#000000' --foreground='#FFFFFF' "$1" >/dev/null 2>&1 && [[ -s "$2" ]]
}

for ext in GTL GBL; do
    render "$TMP/export.$ext" "$TMP/ours.$ext.png" || { echo "FAIL: gerbv on our $ext"; exit 1; }
    render "$KIT/S5M0PCBA1.$ext" "$TMP/ref.$ext.png" || { echo "FAIL: gerbv on the reference $ext"; exit 1; }
done

python3 - "$TMP" "$HASH_MAX" "$INK_MAX" <<'PY'
import sys
import warnings
warnings.simplefilter("ignore", DeprecationWarning)
from PIL import Image

tmp, hash_max, ink_max = sys.argv[1], int(sys.argv[2]), float(sys.argv[3])
fails = 0


def load(path):
    return Image.open(path).convert("L").point(lambda v: 255 if v > 48 else 0)


def ink(m):
    # Same rule as scripts/gerber-export-diff.sh and pcb-export-pour-proof.sh: a
    # resampled pixel is ink when it is brighter than the halfway mark.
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


for ext in ("GTL", "GBL"):
    a = norm(load(f"{tmp}/ref.{ext}.png"))
    b = norm(load(f"{tmp}/ours.{ext}.png"))
    if a is None or b is None:
        print(f"FAIL  {ext} layer: one of the two is empty")
        fails += 1
        continue
    dh = sum(x != y for x, y in zip(dhash(a), dhash(b)))
    ia, ib = 100.0 * ink(a) / (256 * 256), 100.0 * ink(b) / (256 * 256)
    ok = dh < hash_max and abs(ia - ib) <= ink_max
    print(f"{'PASS' if ok else 'FAIL'}  {ext} whole layer vs the kit: dhash {dh}/1024 "
          f"(max {hash_max}), ink {ib:.2f} % against {ia:.2f} % "
          f"(delta {abs(ia - ib):.2f} pt, max {ink_max})")
    if not ok:
        fails += 1

print()
if fails:
    print(f"pcb-export-pad-proof: {fails} FAILED")
    sys.exit(1)
print("pcb-export-pad-proof: ALL GREEN (pads and vias leave as the kit's own copper)")
PY
rc=$?
[[ "$FAILS" -eq 0 && "$rc" -eq 0 ]] || exit 1
