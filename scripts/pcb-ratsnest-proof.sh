#!/usr/bin/env bash
# pcb-ratsnest-proof.sh — PCB-A1's proof on the REAL board, through the REAL GUI.
#
# The claim: a board that is fully routed has an empty ratsnest, a net whose
# copper is taken away ENTERS it with exactly the edges it misses, and routing it
# back with the routing gesture takes it out again — with the DRC staying at zero
# and the digest coming back to the value it had before. Then E5: with two
# incomplete nets, highlighting one erases the other's edges (proved by counting
# the two net colours in the captures, not by looking).
#
#   as routed:   S5M0PCBA1.PcbDoc as Altium routed it   -> 0 edges
#   unrouted:    PCBTRACKDEL NET NetD10_1               -> 1 edge, painted
#   routed:      PCBROUTE NET NetD10_1 LAYER 1 …        -> 0 edges, DRC 0 violations
#   round trip:  the digest returns to its original value
#   E5:          XNET NetD10_1 / NetD10_2               -> the other net's edge goes
#
# Run it from the repository root, under an X server:
#   xvfb-run -a env QT_QPA_PLATFORM=xcb bash scripts/pcb-ratsnest-proof.sh
#
# Environment:
#   VIKICAD_PCB_REF   directory holding S5M0PCBA1.PcbDoc (default ~/computer/pcbdoc-ref)
#   VIKICAD_KEEP_CAPTURES=<dir>   keeps the captures there (default: a temp dir,
#                                 printed, and the trap erases it like gui-smoke)
#
# Exits non-zero on any FAIL. Instance-scoped systemd unit and IPC socket: several
# agents build this repository on one machine, and a shared unit name means one
# run's stop kills another run's GUI (see gui-smoke.sh).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
REF="${VIKICAD_PCB_REF:-$HOME/computer/pcbdoc-ref}"
BOARD="$REF/S5M0PCBA1.PcbDoc"
UNIT="${VIKICAD_PROOF_UNIT:-vikicad-ratsnest-$$}"
export VIKICAD_SOCKET="${VIKICAD_PROOF_SOCKET:-vikicad-ratsnest-$$}"
TMP="$(mktemp -d /tmp/vikicad-ratsnest.XXXXXX)"
OUT="$TMP"

cleanup() {
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    if [[ -n "${VIKICAD_KEEP_CAPTURES:-}" ]]; then
        mkdir -p "$VIKICAD_KEEP_CAPTURES"
        cp -f "$TMP"/*.png "$VIKICAD_KEEP_CAPTURES"/ 2>/dev/null
        echo "pcb-ratsnest-proof: captures kept in $VIKICAD_KEEP_CAPTURES"
    fi
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

FAILS=0
pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; FAILS=$((FAILS + 1)); }
die() { fail "$1"; echo "pcb-ratsnest-proof: $1 — stopping"; exit 1; }

rpc() { "$CLI" connect "$@" 2>/dev/null; }
jget() { python3 -c 'import json,sys; d=json.loads(sys.argv[1]); print(eval(sys.argv[2]))' "$1" "$2"; }
msgs() {
    python3 - "$1" <<'PY'
import json,sys
d=json.loads(sys.argv[1])
for m in d.get('result',{}).get('messages',[]):
    print(m)
PY
}
coord() { # "<line with (x,y) pairs>" <index> <x|y>
    python3 - "$1" "$2" "$3" <<'PY'
import re,sys
m=list(re.finditer(r'\(([-\d.]+),([-\d.]+)\)', sys.argv[1]))[int(sys.argv[2])]
print(m.group(1) if sys.argv[3]=='x' else m.group(2))
PY
}
colour_of() { python3 -c 'import re,sys; print(re.search(r"colour (#[0-9a-f]{6})", sys.argv[1]).group(1))' "$1"; }
first_net_line() { msgs "$1" | grep -E '^[0-9]+ net\(s\)' | head -1; }

[[ -x "$CLI" && -x "$GUI" ]] || die "build first: missing $CLI or $GUI"
[[ -f "$BOARD" ]] || die "reference board absent: $BOARD"

rpc ping >/dev/null 2>&1 || true
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die "systemd-run failed"

up=""
for _ in $(seq 1 60); do
    if jget "$(rpc ping)" "d['result'].get('pong')" 2>/dev/null | grep -q True; then up=1; break; fi
    sleep 0.2
done
[[ -n "$up" ]] || die "the GUI did not answer ping within 12 s"
pass "gui up on $VIKICAD_SOCKET"

out="$(rpc open "$BOARD")"
[[ "$(jget "$out" "d.get('ok')")" == "True" ]] && pass "open S5M0PCBA1.PcbDoc" || die "open: $out"

# ---- 1. the board as it came ---------------------------------------------
out="$(rpc exec "PCBRATSNEST")"
LINE="$(first_net_line "$out")"
echo "      $LINE"
echo "$LINE" | grep -q '0 incomplete' && pass "as routed: nothing missing" || fail "as routed: $LINE"
BEFORE_DIGEST="$(msgs "$out" | grep '^digest' | head -1 | awk '{print $2}')"
pass "digest $BEFORE_DIGEST"

# ---- 2. take NetD10_1's copper away --------------------------------------
out="$(rpc exec "PCBTRACKDEL NET NetD10_1")"
[[ "$(jget "$out" "d.get('ok')")" == "True" ]] && pass "PCBTRACKDEL NET NetD10_1" || fail "trackdel: $out"

out="$(rpc exec "PCBRATSNEST NET NetD10_1")"
EDGE="$(msgs "$out" | grep -E '^  pad ' | head -1)"
[[ -n "$EDGE" ]] && pass "unrouted edge: $EDGE" || fail "unrouted: no edge"
msgs "$out" | grep -q 'edges=1' && pass "unrouted: NetD10_1 edges=1" || fail "unrouted: edges != 1"
UNROUTED_DIGEST="$(msgs "$out" | grep '^digest' | head -1 | awk '{print $2}')"
[[ "$UNROUTED_DIGEST" != "$BEFORE_DIGEST" ]] && pass "unrouted digest moved: $UNROUTED_DIGEST" \
                                            || fail "unrouted digest unchanged"

out="$(rpc exec "PCBRATSNEST")"
BOARD_LINE="$(first_net_line "$out")"
echo "      $BOARD_LINE"
echo "$BOARD_LINE" | grep -q '1 incomplete' && pass "unrouted: the board counts 1 incomplete" \
                                            || fail "unrouted: board count"

# Frame the net: a 4 mm edge on a 90 mm board is a proof of nothing at full zoom.
AX="$(coord "$EDGE" 0 x)"; AY="$(coord "$EDGE" 0 y)"
BX="$(coord "$EDGE" 1 x)"; BY="$(coord "$EDGE" 1 y)"
ZOOMBOX="$(python3 - "$AX" "$AY" "$BX" "$BY" <<'PY'
import sys
x1,y1,x2,y2 = (float(v) for v in sys.argv[1:5])
m = 3.0
print("%.6f,%.6f %.6f,%.6f" % (min(x1,x2)-m, min(y1,y2)-m, max(x1,x2)+m, max(y1,y2)+m))
PY
)"
rpc exec "ZOOM W $ZOOMBOX" >/dev/null
sleep 0.3
rpc screenshot "$OUT/1-before-routing.png" >/dev/null
pass "capture 1-before-routing.png (zoom $ZOOMBOX)"

# ---- 3. route the net back with the routing gesture ----------------------
MIDX="$AX"
MIDY="$(python3 -c "print(round(float('$BY') + 1.85, 6))")"
out="$(rpc exec "PCBROUTE NET NetD10_1 LAYER 1 $AX,$AY $MIDX,$MIDY $BX,$BY")"
echo "$(msgs "$out")" | head -6 | sed 's/^/      /'
msgs "$out" | grep -qi 'segment' && pass "PCBROUTE wrote segments" || fail "PCBROUTE: $(msgs "$out" | head -2)"
msgs "$out" | grep -qi 'refus' && fail "PCBROUTE refused a segment" || true

# ---- 4. the net has left the ratsnest ------------------------------------
out="$(rpc exec "PCBRATSNEST NET NetD10_1")"
msgs "$out" | grep -q 'edges=0' && pass "routed: NetD10_1 edges=0" || fail "routed: still incomplete"
msgs "$out" | grep -q '(complete)' && pass "routed: (complete)" || fail "routed: not complete"

out="$(rpc exec "PCBRATSNEST")"
AFTER_LINE="$(first_net_line "$out")"
echo "      $AFTER_LINE"
echo "$AFTER_LINE" | grep -q '0 incomplete' && pass "after: nothing missing" || fail "after: $AFTER_LINE"
AFTER_DIGEST="$(msgs "$out" | grep '^digest' | head -1 | awk '{print $2}')"
[[ "$AFTER_DIGEST" == "$BEFORE_DIGEST" ]] && pass "round trip: digest back to $AFTER_DIGEST" \
                                          || fail "digest $AFTER_DIGEST != $BEFORE_DIGEST"

sleep 0.3
rpc screenshot "$OUT/2-after-routing.png" >/dev/null
pass "capture 2-after-routing.png"

# ---- 5. the DRC did not move --------------------------------------------
out="$(rpc exec "PCBDRC")"
msgs "$out" | grep -qiE '0 violation|violations +0' && pass "PCBDRC 0 violations" \
                                                     || fail "PCBDRC: $(msgs "$out" | head -3)"

# ---- 6. the two captures really differ ----------------------------------
python3 - "$OUT/1-before-routing.png" "$OUT/2-after-routing.png" <<'PY'
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert('RGB')
b = Image.open(sys.argv[2]).convert('RGB')
if a.size != b.size:
    print("FAIL  captures differ in size"); raise SystemExit(1)
diff = ImageChops.difference(a, b)
px = sum(1 for p in diff.getdata() if max(p) > 16)
bp = px * 10000 // (a.size[0] * a.size[1])
print("      size %s, %d px > 16 levels (%d bp), bbox %s" % (a.size, px, bp, diff.getbbox()))
raise SystemExit(0 if px > 800 else 1)
PY
[[ $? -eq 0 ]] && pass "the ratsnest edge is gone from the picture" || fail "captures too close"

# ---- 7. E5: a highlighted net erases the other nets' edges ---------------
rpc exec "PCBTRACKDEL NET NetD10_1" >/dev/null
rpc exec "PCBTRACKDEL NET NetD10_2" >/dev/null
out="$(rpc exec "PCBRATSNEST")"
N1_LINE="$(msgs "$out" | grep '^NET NetD10_1' | head -1)"
N2_LINE="$(msgs "$out" | grep '^NET NetD10_2' | head -1)"
E1="$(msgs "$out" | grep -E '^  pad ' | head -1)"
E2="$(msgs "$out" | grep -E '^  pad ' | tail -1)"
msgs "$out" | grep -q '2 incomplete' && pass "two nets are incomplete" || fail "expected 2 incomplete"

BOX="$(python3 - "$E1" "$E2" <<'PY'
import re,sys
pts=[]
for line in sys.argv[1:3]:
    for m in re.finditer(r'\(([-\d.]+),([-\d.]+)\)', line):
        pts.append((float(m.group(1)), float(m.group(2))))
xs=[p[0] for p in pts]; ys=[p[1] for p in pts]
m=3.0
print("%.6f,%.6f %.6f,%.6f" % (min(xs)-m, min(ys)-m, max(xs)+m, max(ys)+m))
PY
)"
rpc exec "ZOOM W $BOX" >/dev/null
sleep 0.3
rpc screenshot "$OUT/3-two-nets.png" >/dev/null
rpc exec "XNET NetD10_1" >/dev/null
sleep 0.3
rpc screenshot "$OUT/4-highlight-NetD10_1.png" >/dev/null
rpc exec "XNET NetD10_2" >/dev/null
sleep 0.3
rpc screenshot "$OUT/5-highlight-NetD10_2.png" >/dev/null
rpc exec "XNET" >/dev/null   # clear the highlight

C1="$(colour_of "$N1_LINE")"
C2="$(colour_of "$N2_LINE")"
echo "      colours: NetD10_1 $C1 · NetD10_2 $C2"
python3 - "$OUT/3-two-nets.png" "$OUT/4-highlight-NetD10_1.png" \
          "$OUT/5-highlight-NetD10_2.png" "$C1" "$C2" <<'PY'
import sys
from PIL import Image
def count(path, hexcol, tol=40):
    want = tuple(int(hexcol[i:i+2], 16) for i in (1, 3, 5))
    im = Image.open(path).convert('RGB')
    n = 0
    for p in im.getdata():
        if abs(p[0]-want[0]) + abs(p[1]-want[1]) + abs(p[2]-want[2]) <= tol:
            n += 1
    return n
two, h1, h2, c1, c2 = sys.argv[1:6]
a1, a2 = count(two, c1), count(two, c2)
b1, b2 = count(h1, c1), count(h1, c2)
d1, d2 = count(h2, c1), count(h2, c2)
print("      both edges   : net1 %d px, net2 %d px" % (a1, a2))
print("      highlight #1 : net1 %d px, net2 %d px" % (b1, b2))
print("      highlight #2 : net1 %d px, net2 %d px" % (d1, d2))
raise SystemExit(0 if (a1 > 20 and a2 > 20 and b1 > 20 and b2 <= 2 and d1 <= 2 and d2 > 20) else 1)
PY
[[ $? -eq 0 ]] && pass "highlighting a net erases the other nets' edges (colour evidence)" \
               || fail "E5 extinction not proved by the colours"

echo
if [[ $FAILS -eq 0 ]]; then echo "pcb-ratsnest-proof: ALL PASS"; else echo "pcb-ratsnest-proof: $FAILS FAIL row(s)"; fi
exit $(( FAILS > 0 ))
