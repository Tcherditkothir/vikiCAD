#!/usr/bin/env bash
# make-ergo-vkd.sh — the vikicad twin of scripts/fixtures/ergo-sb/ergo-sb.kicad_sch.
#
# The eeschema fixture is NOT touched (it is the reference, and S3.0 measured it):
# this script builds the SAME circuit in vikiCAD's own format, with the same
# electrical outcome, so that sch-ergo-bench.sh --target vikicad measures the
# same scenario on a comparable sheet:
#
#   5 x C (100n)  whose pin 1 hangs on a VCC label   -> net VCC, 5 pins
#   5 x R (10k)   whose pin 2 hangs on a GND label   -> net GND, 5 pins
#   10 pins left unconnected (the netlist says so)
#
# The 5 capacitors are on ONE row (y = 30 mm) and the 5 resistors on another
# (y = 60 mm), 15 mm apart horizontally: the harness selects the capacitors with
# ONE rubber band across the row (the crossing direction), exactly as a user
# would.
#
#   make-ergo-vkd.sh OUT.vkd
#
# Geometry comes from the shipped library and is asserted, not assumed:
#   C  base (0,0)  pins: tip (0,0)   and (+3.81, 0)   [$ viKicad-cli SYMBLIB C]
#   R  base (0,0)  pins: tip (-2.54, 0) and (+7.62, 0) [$ vikicad-cli SYMBLIB R]
# If a symbol changes, the NETLIST check at the end fails loudly.
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
CLI=${VIKICAD_CLI:-$ROOT/build/debug/cli/vikicad-cli}
OUT=${1:-}
if [ -z "$OUT" ]; then
    echo "usage: $0 OUT.vkd" >&2
    exit 2
fi
if [ ! -x "$CLI" ]; then
    echo "make-ergo-vkd: vikicad-cli absent ($CLI) — build first" >&2
    exit 3
fi

CAP_Y=30
RES_Y=60
STUB=6            # label stub length, mm
CAP_X=(20 35 50 65 80)

CMD=()
add() { CMD+=(--exec "$1"); }

i=0
for x in "${CAP_X[@]}"; do
    i=$((i + 1))
    add "SYMBOL C $x,$CAP_Y 0 NONE C$i 100n"
done
i=0
for x in "${CAP_X[@]}"; do
    i=$((i + 1))
    add "SYMBOL R $x,$RES_Y 0 NONE R$i 10k"
    # pin 2 tip is +7.62 mm: the wire starts exactly ON it (coincidence, no snap)
    tips=$(python3 -c "print('%.2f' % ($x + 7.62))")
    add "WIRE $tips,$RES_Y $tips,$((RES_Y + STUB))"
    add "NLABEL GND $tips,$((RES_Y + STUB))"
done
i=0
for x in "${CAP_X[@]}"; do
    i=$((i + 1))
    add "WIRE $x,$CAP_Y $x,$((CAP_Y - STUB))"
    add "NLABEL VCC $x,$((CAP_Y - STUB))"
done

rm -f "$OUT"
"$CLI" new "${CMD[@]}" --save-as "$OUT" >"$OUT.log" 2>&1
rc=$?
if [ $rc -ne 0 ] || [ ! -f "$OUT" ]; then
    echo "make-ergo-vkd: generation failed (rc=$rc), see $OUT.log" >&2
    cat "$OUT.log" >&2
    exit 4
fi

# ---------------------------------------------------------------- verification
# The netlist is the contract: 2 named nets of 5 pins each, 10 orphan pins.
net=$("$CLI" open "$OUT" --exec "NETLIST" |
      python3 -c 'import json,sys; print("\n".join(json.load(sys.stdin)["result"]["messages"]))')
ok=1
printf '%s\n' "$net" | grep -q '^net VCC .*pins=5: C1-1 C2-1 C3-1 C4-1 C5-1' || ok=0
printf '%s\n' "$net" | grep -q '^net GND .*pins=5: R1-2 R2-2 R3-2 R4-2 R5-2' || ok=0
printf '%s\n' "$net" | grep -q 'components=10 pins=20 nets=2 named=2 orphans=10' || ok=0
if [ "$ok" -ne 1 ]; then
    echo "make-ergo-vkd: the generated sheet is NOT electrically right — netlist:" >&2
    printf '%s\n' "$net" >&2
    exit 5
fi

rm -f "$OUT.log" "$OUT-shm" "$OUT-wal"
printf 'make-ergo-vkd: %s (5 C 100n on a row y=%s, 5 R 10k on y=%s, VCC/GND 5 pins each)\n' \
    "$OUT" "$CAP_Y" "$RES_Y"
