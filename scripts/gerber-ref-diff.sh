#!/usr/bin/env bash
# gerber-ref-diff.sh — visual diff of VikiCAD's Gerber rendering against
# gerbv (the reference renderer), layer by layer, on the real Altium kits.
#
# For every Gerber/Excellon layer of the reference kits:
#   1. gerbv exports the layer to PNG (CLI, white on black, fixed DPI);
#   2. VikiCAD opens the SAME single file headless (IPC "open" routes a lone
#      fab file through the kit importer) and takes a CLEAN screenshot
#      (`screenshot PATH clean` = no grid/UCS icon/crosshair overlays — they
#      used to pollute the ink bounding box and skew every comparison);
#   3. both renders become COVERAGE maps on a COMMON grid, then the same
#      32x32 dhash as gui-smoke.sh plus an ink-density delta.
#
#   Why coverage-on-a-common-grid and not "binary mask -> resize": the two
#   rasters are not the same animal. gerbv exports the artwork cropped to
#   its bbox at 400 dpi (0.064 mm/px, hard edges); the VikiCAD capture is
#   the fit-zoom canvas (≈150 dpi, ANTIALIASED). Binarizing both at their
#   own scale made two measurements disagree in opposite directions:
#     - a pixel 12 % blended towards the layer colour counted as full ink
#       (any |ΔRGB| sum > 30), fattening every VikiCAD edge;
#     - the 400 dpi reference cannot be compared to a 150 dpi capture at
#       400 dpi resolution: upsampling the coarse render and thresholding
#       it turns its 1-2 px anti-aliasing ramp into solid ink.
#   Measured on S5M0PCBB1.GBL (2026-11-30), same screenshots:
#     old mask rule  dhash=219 ink 84.5% / 89.2%  delta=4.8  FAIL
#     coverage rule  dhash=100 ink 82.0% / 81.8%  delta=0.3  PASS
#   The residual disagreement is edge-only: 92.4 % of the XOR of the two
#   masks sits within ±1 px of a reference edge, 99.5 % within ±2 px, i.e.
#   no shape is missing, added or filled — hence no threshold was relaxed.
#
#   Concretely: gerbv's white ink is binarized and area-averaged (BOX) down
#   to the capture's own pixel grid; the capture becomes a per-pixel ink
#   COVERAGE (projection of the pixel colour on the bg->ink axis, clamped
#   to [0,1]) so a half-covered pixel weighs half. Ink on the VikiCAD side
#   is the dominant colour differing from the canvas background (sampled at
#   a corner) so BLACK layers on the dark canvas (drills) count as ink too.
#
# Valid-but-EMPTY layers (Altium ships header-only GKO/GM1): both renderers
# produce an empty image -> PASS "both empty". Empty on one side only is a
# real geometry FAIL.
#
# Exit 0 with "SKIP" when gerbv is not installed (sudo needed -> Lex):
#   sudo apt install gerbv
# NOT part of gui-smoke.sh (needs gerbv + the private kits).
#
# Thresholds: UNCHANGED since the 2026-07-17 calibration. Re-measured on
# 2026-11-30 over the same 32 layers with the coverage-on-a-common-grid
# comparison: dhash median ~24, worst 147 (S5M0PCBB1.TXT, drill disks whose
# 1-2 px features are at the capture's resolution limit), ink-delta 0-2
# points. A defect must move more than 3 % of the board's ink or 170 dhash
# bits to be reported — measured with mutated captures (a 60x40 px = 0.55 %
# patch and a 2 px shift stay below that, by design, before and after).

set -uo pipefail

if ! command -v gerbv >/dev/null 2>&1; then
    echo "SKIP: gerbv non installe (sudo apt install gerbv)"
    exit 0
fi

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
# Own unit unless the caller (gui-smoke.sh) already opened one: two harnesses on
# one machine must not stop each other's GUI.
UNIT="${VIKICAD_GUI_UNIT:-vikicad-gui-$$}"
# Instance-scoped IPC (see AGENT.md §1b): this script starts its own unit, so
# it must give it a socket name of its own. With the shared default name, the
# unit could not bind while the user's window owned "vikicad" — and a second
# instance never displaces a live one by design.
export VIKICAD_SOCKET="vikicad-refdiff-$$"
TMP="$(mktemp -d /tmp/vikicad-refdiff.XXXXXX)"
KITS=(/home/lex/computer/pcb-ref/S5M0PCBA /home/lex/computer/pcb-ref/S5M0PCBB)
DPI=400

# Re-measured 2026-11-30 over the same 32 layers, all PASS (coverage rule):
# worst 147 (PCBB1.TXT drills), then 100 (PCBB1.GBL) and 83 (PCBB1.GM15);
# median ~24. The copper layers that used to sit at 205-228 were reading
# their own 1-2 px anti-aliasing ramp as copper: with area-true coverage
# they land at 100/51, and the ink-delta drops from 5 % to 0 %.
REF_HASH_MAX=170 # dhash bits out of 1024 (observed max 147, PCBB1.TXT drills)
INK_DELTA_MAX=3  # |ink% A - ink% B| in percent points (observed max 2)

FAILS=0
ROWS=()

cleanup() {
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

record() { # status name detail
    ROWS+=("$1|$2|$3")
    [[ "$1" == FAIL ]] && FAILS=$((FAILS + 1))
}

print_table() {
    echo
    printf '%-4s | %-42s | %s\n' RES LAYER DETAIL
    printf -- '-----+--------------------------------------------+---------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-42s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [[ "$FAILS" -eq 0 ]]; then echo "gerber-ref-diff: ALL GREEN (${#ROWS[@]} layers)"
    else echo "gerber-ref-diff: $FAILS FAILED out of ${#ROWS[@]} layers"; fi
}

jget() {
    printf '%s' "$1" | python3 -c \
        "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null
}

rpc() { "$CLI" connect "$@" 2>/dev/null; }

# Normalized geometry comparison: coverage maps on a common grid, compared
# with the same dhash logic as gui-smoke.sh, plus an ink-density delta.
# Prints: "hash_dist ink_delta", "BOTHEMPTY -", or "ERR <reason>".
ink_cmp() { # gerbv-image vikicad-image
    python3 - "$1" "$2" <<'PYEOF'
import sys
import warnings
warnings.simplefilter("ignore")
from collections import Counter
from PIL import Image

def dhash(img, size=32):
    small = img.resize((size + 1, size), Image.LANCZOS)
    px = list(small.getdata())
    bits = []
    for row in range(size):
        line = px[row * (size + 1):(row + 1) * (size + 1)]
        bits.extend(1 if line[c] < line[c + 1] else 0 for c in range(size))
    return bits

def ref_coverage(path):
    # gerbv export: artwork cropped to its bbox, ink brighter than the
    # black background. Kept as a 0/255 mask at NATIVE dpi; it is averaged
    # down to the capture's grid by the caller.
    img = Image.open(path).convert("L")
    m = img.point(lambda v: 255 if v > 48 else 0)
    box = m.getbbox()
    return None if box is None else m.crop(box)

def viki_coverage(path):
    # Clean canvas capture: ink colour = the dominant colour that differs
    # from the canvas background (corner pixel). Each pixel becomes its
    # COVERAGE along bg->ink (0 = background, 255 = pure ink), so an
    # antialiased edge pixel weighs exactly what it covers instead of
    # counting as full ink the moment it moves by more than 30/765.
    img = Image.open(path).convert("RGB")
    w, h = img.size
    p = img.load()
    bg = p[0, 0]
    ink = None
    for col, _n in Counter(img.getdata()).most_common():
        if sum(abs(col[i] - bg[i]) for i in range(3)) > 30:
            ink = col
            break
    if ink is None:  # blank capture: one uniform colour, no ink at all
        return None
    d = [ink[i] - bg[i] for i in range(3)]
    dd = float(d[0] * d[0] + d[1] * d[1] + d[2] * d[2])
    m = Image.new("L", (w, h), 0)
    mp = m.load()
    for y in range(h):
        for x in range(w):
            r, g, b = p[x, y]
            t = ((r - bg[0]) * d[0] + (g - bg[1]) * d[1] + (b - bg[2]) * d[2]) / dd
            mp[x, y] = 0 if t <= 0.0 else (255 if t >= 1.0 else int(round(t * 255)))
    box = m.getbbox()
    return None if box is None else m.crop(box)

a = ref_coverage(sys.argv[1])
b = viki_coverage(sys.argv[2])
if a is None and b is None:
    print("BOTHEMPTY -")  # valid empty layer on both sides
elif a is None or b is None:
    print("ERR", "gerbv-empty-but-vikicad-not" if a is None
          else "vikicad-empty-but-gerbv-not")
else:
    # Common grid = the COARSER of the two (the canvas capture, in practice).
    # Area-average the fine reference down to it; never blow the coarse
    # render up, which would manufacture ink out of its AA ramp.
    grid = b.size if b.size[0] <= a.size[0] else a.size
    if a.size != grid:
        a = a.resize(grid, Image.BOX)
    if b.size != grid:
        b = b.resize(grid, Image.BOX)
    n = float(grid[0] * grid[1])
    ia = sum(a.getdata()) / (255.0 * n)
    ib = sum(b.getdata()) / (255.0 * n)
    ha, hb = dhash(a), dhash(b)
    print(sum(x != y for x, y in zip(ha, hb)), round(abs(ia - ib) * 100))
PYEOF
}

# ---- build + start the GUI (same pattern as gui-smoke.sh) -------------------
echo "gerber-ref-diff: building (no-op when up to date)..."
cmake --build "$ROOT/build/debug" --parallel "$(nproc)" >"$TMP/build.log" 2>&1 || {
    tail -20 "$TMP/build.log"; echo "build failed"; exit 1; }
[[ -x "$CLI" && -x "$GUI" ]] || { echo "missing $CLI or $GUI"; exit 1; }

systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || { echo "systemd-run failed"; exit 1; }
up=""
for _ in $(seq 1 50); do
    [[ "$(jget "$(rpc ping)" "d['result'].get('pong')")" == "True" ]] && { up=1; break; }
    sleep 0.2
done
[[ -n "$up" ]] || { echo "GUI did not answer ping within 10 s"; exit 1; }

# ---- per-layer diff ---------------------------------------------------------
for kit in "${KITS[@]}"; do
    [[ -d "$kit" ]] || { record SKIP "$(basename "$kit")" "kit absent"; continue; }
    for f in "$kit"/*; do
        base="$(basename "$f")"
        ext="${base##*.}"
        # Fab layers only: Gerber (G**) + Excellon (.TXT that IS a drill file).
        case "${ext^^}" in
            G*[A-Z0-9]) ;;
            TXT) head -c 4096 "$f" | grep -q '^M48' || continue ;;
            *) continue ;;
        esac
        name="$(basename "$kit")/$base"

        ref="$TMP/ref_$base.png"
        got="$TMP/viki_$base.png"
        if ! gerbv --export=png --output="$ref" --dpi="$DPI" --border=0 \
                --background='#000000' --foreground='#FFFFFF' "$f" \
                >/dev/null 2>&1 || [[ ! -s "$ref" ]]; then
            record FAIL "$name" "gerbv export failed"
            continue
        fi
        out="$(rpc open "$f")"
        if [[ "$(jget "$out" "d['result'].get('ok')")" != "True" ]]; then
            record FAIL "$name" "vikicad open failed: $out"
            continue
        fi
        out="$(rpc screenshot "$got" clean)"
        if [[ "$(jget "$out" "d.get('ok')")" != "True" || ! -s "$got" ]]; then
            record FAIL "$name" "vikicad screenshot failed"
            continue
        fi

        read -r hdist inkdelta <<<"$(ink_cmp "$ref" "$got")"
        if [[ "$hdist" == "BOTHEMPTY" ]]; then
            record PASS "$name" "both empty (valid empty layer)"
        elif [[ "$hdist" == "ERR" ]]; then
            record FAIL "$name" "comparison error: $inkdelta"
        elif [[ "$hdist" -le "$REF_HASH_MAX" && "$inkdelta" -le "$INK_DELTA_MAX" ]]; then
            record PASS "$name" "dhash=$hdist ink-delta=$inkdelta%"
        else
            record FAIL "$name" "dhash=$hdist (max $REF_HASH_MAX) ink-delta=$inkdelta% (max $INK_DELTA_MAX)"
        fi
    done
done

print_table
[[ "$FAILS" -eq 0 ]]
