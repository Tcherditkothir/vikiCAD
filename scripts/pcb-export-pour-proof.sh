#!/usr/bin/env bash
# pcb-export-pour-proof.sh — the CAM side of PCB-EXPORT-POUR (card t_b67c106d).
#
# THE CLAIM. A pour read from a .PcbDoc is NOT a hatch: the reader writes each
# island of the fill as a closed polyline of width 0 tagged `pcb.role = region`
# and each cut-out as another one tagged `region_hole`. The writer used to stroke
# them, i.e. draw the ground plane with a zero-size aperture — measured on
# S5M0PCBA1 as 5.99 % ink against the reference layer's 80.70 %. They now leave
# as G36/G37 copper, in the order the Altium Gerber of this board uses: the pours
# that carry cut-outs (dark), all their cut-outs (%LPC), then the pours that
# carry none (dark again) — a clear region erases everything drawn before it.
#
# WHAT THIS SCRIPT MEASURES, with gerbv as the only judge (VikiCAD's renderer is
# out of the loop):
#   1. STRUCTURE, object for object: the POUR's own .GTL/.GBL blocks must carry the
#      same number of dark and clear G36 contours as the reference kit layer —
#      3 + 171 on the top copper, 11 + 103 on the bottom. A pour that falls back to
#      a stroke, or a cut-out filed under the wrong island, moves those counts.
#      Since PCB-EXPORT-PAD (issue #19) the layer also carries one filled contour
#      per pad and per via, so only the pour's prefix is counted here (the pour is
#      written first) — the pad/via contours are `pcb-export-pad-proof.sh`'s.
#   2. THE POUR ALONE, gerbv vs gerbv: both files are cut down to their pour blocks
#      (every stroke, flash and pad contour dropped) and the two renders must
#      agree — dhash < 30/1024 and |ink delta| <= 1 point.
#   3. PCBDRC stays 0 violation on the imported board after the round trip.
# The whole layer is PRINTED (share of the reference's ink, floor 85 %): the strict
# whole-layer comparison — dhash < 30/1024 and |ink delta| <= 1 point against the
# kit's own .GTL/.GBL — is `pcb-export-pad-proof.sh`'s, which needs the pads and
# the vias in the file to be reachable at all.
#
# Exit 0 with "SKIP" when gerbv or the reference board is absent.
# Pure CLI + gerbv: no GUI, no systemd unit.
set -uo pipefail

if ! command -v gerbv >/dev/null 2>&1; then
    echo "SKIP: gerbv non installe (sudo apt install gerbv)"
    exit 0
fi

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI=${CLI:-"$ROOT/build/debug/cli/vikicad-cli"}
SRC=/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
KIT=/home/lex/computer/pcb-ref/S5M0PCBA
TMP="$(mktemp -d /tmp/vikicad-exportpour.XXXXXX)"
DPI=400
HASH_MAX=30 # dhash bits out of 1024 — gerbv vs gerbv on the same objects
INK_MAX=1   # |ink% reference - ink% export| in percent points
PLANE_MIN=85 # whole-layer ink, in % of the reference's: the plane is IN there

[[ -x "$CLI" ]] || { echo "missing $CLI (build first)"; exit 1; }
[[ -f "$SRC" ]] || { echo "SKIP: $SRC absent (reference Altium board)"; exit 0; }
[[ -f "$KIT/S5M0PCBA1.GTL" ]] || { echo "SKIP: kit $KIT absent"; exit 0; }

trap 'rm -rf "$TMP"' EXIT INT TERM

jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }

FAILS=0
record() { # status name detail
    printf '%-4s  %-46s %s\n' "$1" "$2" "${3:-}"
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
    if [[ "$(jget "$out" "d['result']['files'][0]['path']")" != "$TMP/export.$ext" ]]; then
        echo "FAIL: export of $layer failed: $out"
        exit 1
    fi
    skipped="$(jget "$out" "d['result']['files'][0]['skipped']")"
    [[ "$skipped" == "0" ]] || record FAIL "export $ext: nothing skipped" "$skipped skipped"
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

# ---- 3. structure: one G36 per island and per cut-out, same counts as the kit
# PCB-EXPORT-PAD (issue #19) put one filled contour per pad and per via in the
# same layer, so an unqualified G36 count is no longer the pour's. The pour is
# written FIRST (writePourRegions, before the rest of the layer — that ordering is
# the pour's own contract), so the pour's blocks are the first N, where N is the
# number of contours in the reference layer.
counts="$(python3 - "$TMP/export.GTL" "$KIT/S5M0PCBA1.GTL" \
                      "$TMP/export.GBL" "$KIT/S5M0PCBA1.GBL" <<'PY'
import re, sys

def contours(path):
    """(dark, clear, total) over the file's G36 blocks, in paint order."""
    pol, dark, clear, total = 'D', 0, 0, 0
    for line in open(path, errors='ignore'):
        s = line.strip()
        if s.startswith('%LPC'):
            pol = 'C'
        elif s.startswith('%LPD'):
            pol = 'D'
        elif s.startswith('G36'):
            total += 1
            if pol == 'D':
                dark += 1
            else:
                clear += 1
    return dark, clear, total

bad = []
for ours, ref in ((sys.argv[1], sys.argv[2]), (sys.argv[3], sys.argv[4])):
    a_all, b = contours(ours), contours(ref)
    # Keep the pour's own prefix: the reference layer is nothing but pour.
    n = b[2]
    if a_all[2] < n:
        bad.append(f"{ours.split('/')[-1]}: only {a_all[2]} contours, the pour alone "
                   f"has {n}")
        continue
    pol, dark, clear, seen = 'D', 0, 0, 0
    for line in open(ours, errors='ignore'):
        s = line.strip()
        if s.startswith('%LPC'):
            pol = 'C'
        elif s.startswith('%LPD'):
            pol = 'D'
        elif s.startswith('G36'):
            if seen >= n:
                break
            seen += 1
            if pol == 'D':
                dark += 1
            else:
                clear += 1
    a = (dark, clear)
    if a != b[:2]:
        bad.append(f"{ours.split('/')[-1]}: {a[0]} dark + {a[1]} clear, "
                   f"reference {b[0]} + {b[1]}")
print("|".join(bad) if bad else "same")
PY
)"
if [[ "$counts" == "same" ]]; then
    record PASS "G36 islands + cut-outs, same counts as the kit" "3+171 top, 11+103 bottom"
else
    record FAIL "G36 islands + cut-outs, same counts as the kit" "$counts"
fi

# ---- 4. the pour ALONE, gerbv vs gerbv --------------------------------------
# A file cut down to its region blocks: the header/modals stay, every stroke and
# flash goes. Same filter on both sides, so the comparison is the pour only.
# Since PCB-EXPORT-PAD (issue #19) the layer also carries one filled contour per
# pad and per via — also G36 blocks — so the filter keeps only the FIRST N blocks
# of a file, N being the number of contours the reference layer has: the pour is
# written first (writePourRegions), so its blocks are that prefix.
regions_only() { # in out maxblocks
    python3 - "$1" "$2" "$3" <<'PY'
import re, sys
out, inr, blocks, keep = [], False, 0, int(sys.argv[3])
for line in open(sys.argv[1], errors='ignore'):
    s = line.strip()
    if s.startswith('G36'):
        inr = blocks < keep
        blocks += 1
        out.append(s)
    elif s.startswith('G37'):
        if inr:
            out.append(s)
        inr = False
    elif inr:
        out.append(s)
    elif s.startswith('%') or s.startswith('G04') or s.startswith('M02') or not s:
        out.append(s)
    elif re.match(r'^G0[123]\*$', s) or re.match(r'^D\d+\*$', s) \
            or s in ('G75*', 'G70*', 'G71*', 'G90*'):
        out.append(s)
open(sys.argv[2], 'w').write('\n'.join(out) + '\n')
PY
}

render() { # gerber out.png
    gerbv --export=png --output="$2" --dpi="$DPI" --border=0 \
        --background='#000000' --foreground='#FFFFFF' "$1" >/dev/null 2>&1 && [[ -s "$2" ]]
}

for ext in GTL GBL; do
    nblocks="$(grep -c '^G36' "$KIT/S5M0PCBA1.$ext")"
    regions_only "$TMP/export.$ext" "$TMP/pour_ours.$ext" "$nblocks"
    regions_only "$KIT/S5M0PCBA1.$ext" "$TMP/pour_ref.$ext" "$nblocks"
    for side in ours ref; do
        render "$TMP/pour_$side.$ext" "$TMP/pour_$side.$ext.png" \
            || { echo "FAIL: gerbv on the $side $ext"; exit 1; }
    done
    render "$TMP/export.$ext" "$TMP/full_ours.$ext.png" || exit 1
    render "$KIT/S5M0PCBA1.$ext" "$TMP/full_ref.$ext.png" || exit 1
done

python3 - "$TMP" "$HASH_MAX" "$INK_MAX" "$PLANE_MIN" <<'PY'
import sys
import warnings
warnings.simplefilter("ignore", DeprecationWarning)
from PIL import Image

tmp, hash_max, ink_max, plane_min = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), float(sys.argv[4])
fails = 0


def load(path):
    return Image.open(path).convert("L").point(lambda v: 255 if v > 48 else 0)


def ink(m):
    # Same rule as scripts/gerber-export-diff.sh and pcb-pours-carve-proof.sh: a
    # resampled pixel is ink when it is brighter than the halfway mark, so a
    # normalized (antialiased) edge counts by what it covers.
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
    a = norm(load(f"{tmp}/pour_ref.{ext}.png"))
    b = norm(load(f"{tmp}/pour_ours.{ext}.png"))
    if a is None or b is None:
        print(f"FAIL  {ext} pour: one of the two has no region at all")
        fails += 1
        continue
    dh = sum(x != y for x, y in zip(dhash(a), dhash(b)))
    ia, ib = 100.0 * ink(a) / (256 * 256), 100.0 * ink(b) / (256 * 256)
    ok = dh < hash_max and abs(ia - ib) <= ink_max
    print(f"{'PASS' if ok else 'FAIL'}  {ext} pour alone: dhash {dh}/1024 "
          f"(max {hash_max}), ink {ib:.2f} % against {ia:.2f} % "
          f"(delta {abs(ia - ib):.2f} pt, max {ink_max})")
    if not ok:
        fails += 1
    # The whole layer, MEASURED: how much of the reference's copper the layer
    # carries once pads and vias are in it too (PCB-EXPORT-PAD, issue #19 — the
    # strict whole-layer comparison lives in scripts/pcb-export-pad-proof.sh).
    fa = norm(load(f"{tmp}/full_ref.{ext}.png"))
    fb = norm(load(f"{tmp}/full_ours.{ext}.png"))
    if fa is None or fb is None:
        print(f"FAIL  {ext} layer: one of the two is empty")
        fails += 1
        continue
    fa_i, fb_i = 100.0 * ink(fa) / (256 * 256), 100.0 * ink(fb) / (256 * 256)
    share = 100.0 * fb_i / fa_i if fa_i else 0.0
    ok = share >= plane_min
    print(f"{'PASS' if ok else 'FAIL'}  {ext} layer: {fb_i:.2f} % ink against "
          f"{fa_i:.2f} % = {share:.1f} % of the reference's copper "
          f"(min {plane_min} %: the plane is in the file)")
    if not ok:
        fails += 1

print()
if fails:
    print(f"pcb-export-pour-proof: {fails} FAILED")
    sys.exit(1)
print("pcb-export-pour-proof: ALL GREEN (the pour leaves as the kit's own copper)")
PY
rc=$?
[[ "$FAILS" -eq 0 && "$rc" -eq 0 ]] || exit 1
