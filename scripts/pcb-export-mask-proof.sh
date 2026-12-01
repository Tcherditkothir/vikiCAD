#!/usr/bin/env bash
# pcb-export-mask-proof.sh — the CAM side of PCB-IMPORT-PASTE (card t_20b36d33).
#
# THE CLAIM. A .PcbDoc states no paste and no solder-mask object: Altium DERIVES
# both openings from the pad — `pad size + 2 x expansion`, same shape and
# rotation — and the reader used to produce nothing for those layers. Measured on
# S5M0PCBA1 before this card, `PCB_Paste_Top` carried its 4 Regions6 regions and
# NONE of the pad openings, and the reference `.GTP` carries 114 flashes. The four
# derived layers were missing their content:
#
#   layer            our document   the kit's own Gerber
#   paste top        4 regions      114 flashes + 4 regions   (.GTP)
#   paste bottom     0              18 flashes                 (.GBP)
#   solder top       0              184 flashes                (.GTS)
#   solder bottom    0              87 flashes                 (.GBS)
#
# WHERE THE FIX LIVES. The reader resolves the expansion per pad from the file's
# own fields (Pads6 sub-record 5 offsets 86/90/101/102, cross-read with KiCad 9's
# APAD6) and from the board's own rules (Rules6: PasteMaskExpansion 0mil,
# SolderMaskExpansion 4mil), and writes it on the pad as `pcb.mask.paste` /
# `pcb.mask.solder`. The CAM then writes the opening as a PROJECTION of the pad,
# exactly as it projects a through pad's copper onto every copper layer — the
# opening cannot go stale when a pad moves, and the document stays what the file
# says. Materializing the openings as entities was measured and rejected: a
# REPOSITIONed part left its openings behind and the round-trip case caught it.
#
# WHAT THIS SCRIPT MEASURES, with gerbv as the only judge (VikiCAD's renderer is
# out of the loop):
#   1. NOTHING IS SKIPPED and nothing warns, on the four mask layers;
#   2. STRUCTURE, object for object: our G36 count must equal the reference's
#      (G36 areas + D03 flashes) — 118 = 4 + 114 on paste top, 18, 184, 87;
#   3. THE WHOLE LAYER, gerbv vs gerbv at 400 dpi: dhash < 30/1024 and
#      |ink delta| <= 1 point against the kit's own .GTP/.GBP/.GTS/.GBS;
#   4. PCBDRC stays 0 violation on the imported board (a mask opening is NOT
#      copper: it carries no net, so the clearance check never measures it).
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
TMP="$(mktemp -d /tmp/vikicad-exportmask.XXXXXX)"
DPI=400
HASH_MAX=30 # dhash bits out of 1024 — gerbv vs gerbv on the whole layer
INK_MAX=1   # |ink% reference - ink% export| in percent points

[[ -x "$CLI" ]] || { echo "missing $CLI (build first)"; exit 1; }
[[ -f "$SRC" ]] || { echo "SKIP: $SRC absent (reference Altium board)"; exit 0; }
[[ -f "$KIT/S5M0PCBA1.GTS" ]] || { echo "SKIP: kit $KIT absent"; exit 0; }

trap 'rm -rf "$TMP"' EXIT INT TERM

jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }

FAILS=0
record() { # status name detail
    printf '%-4s  %-52s %s\n' "$1" "$2" "${3:-}"
    [[ "$1" == FAIL ]] && FAILS=$((FAILS + 1))
    return 0
}

# ---- 1. the import, and the four derived layers -----------------------------
out="$("$CLI" open "$SRC" --save-as "$TMP/board.vkd" 2>&1)"
if [[ "$(jget "$out" "d['result'].get('dispatch')")" != "pcbdoc" ]]; then
    echo "FAIL: the .PcbDoc did not import: $out"
    exit 1
fi
echo "imported $(jget "$out" "d['result']['entityCount']") entities -> $TMP/board.vkd"
echo "openings resolved: $(jget "$out" "' '.join(m.strip() for m in d['result']['messages'] if 'opening(s) resolved' in m)")"

# extension : document layer
PAIRS=("GTP:PCB_Paste_Top" "GBP:PCB_Paste_Bottom" "GTS:PCB_Solder_Top" "GBS:PCB_Solder_Bottom")
for pair in "${PAIRS[@]}"; do
    ext="${pair%%:*}"
    layer="${pair#*:}"
    out="$("$CLI" export "$TMP/board.vkd" "$TMP/export.$ext" --layer "$layer" 2>&1)"
    printf '%s' "$out" >"$TMP/export_$ext.json"
    if [[ "$(jget "$out" "d['result']['files'][0]['path']")" != "$TMP/export.$ext" ]]; then
        echo "FAIL: export of $layer failed: $out"
        exit 1
    fi
    skipped="$(jget "$out" "d['result']['files'][0]['skipped']")"
    warn="$(jget "$out" "len(d['result'].get('warnings',[]))")"
    if [[ "$skipped" == "0" && "$warn" == "0" ]]; then
        record PASS "export $ext: nothing skipped, nothing warned" \
               "$(jget "$out" "d['result']['files'][0]['entities']") filled area(s)"
    else
        record FAIL "export $ext: nothing skipped, nothing warned" \
               "$skipped skipped, $warn warning(s)"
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
    record PASS "PCBDRC on the imported board" "0 violation (a mask opening is not copper)"
else
    record FAIL "PCBDRC on the imported board" "$drc"
fi

# ---- 3. structure: one filled contour per opening ---------------------------
counts="$(python3 - "$TMP" "$KIT" <<'PY'
import sys

tmp, kit = sys.argv[1], sys.argv[2]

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

bad, detail = [], []
for ext in ("GTP", "GBP", "GTS", "GBS"):
    a = tally(f"{tmp}/export.{ext}")
    b = tally(f"{kit}/S5M0PCBA1.{ext}")
    detail.append(f"{ext}: {a[0]} contours for {b[0] + b[1]} reference objects "
                  f"({b[0]} areas + {b[1]} flashes)")
    if a[0] != b[0] + b[1]:
        bad.append(detail[-1])
print(("BAD|" + "|".join(bad)) if bad else ("OK|" + "; ".join(detail)))
PY
)"
if [[ "${counts%%|*}" == "OK" ]]; then
    record PASS "one filled contour per opening, layer for layer" "${counts#*|}"
else
    record FAIL "one filled contour per opening, layer for layer" "${counts#*|}"
fi

# ---- 4. the WHOLE layer, gerbv vs gerbv ------------------------------------
render() { # gerber out.png
    gerbv --export=png --output="$2" --dpi="$DPI" --border=0 \
        --background='#000000' --foreground='#FFFFFF' "$1" >/dev/null 2>&1 && [[ -s "$2" ]]
}

for ext in GTP GBP GTS GBS; do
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
    # Same rule as scripts/gerber-export-diff.sh, pcb-export-pour-proof.sh and
    # pcb-export-pad-proof.sh: a resampled pixel is ink above the halfway mark.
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


for ext in ("GTP", "GBP", "GTS", "GBS"):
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
    print(f"pcb-export-mask-proof: {fails} FAILED")
    sys.exit(1)
print("pcb-export-mask-proof: ALL GREEN (the mask openings are the kit's own openings)")
PY
rc=$?
[[ "$FAILS" -eq 0 && "$rc" -eq 0 ]] || exit 1
