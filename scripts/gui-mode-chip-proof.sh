#!/usr/bin/env bash
# t_dbb9537f — proof of the MODE CHIP, headless.
#
# What it proves, and with which raw output:
#   1. `query ui` publishes mode{doc,view,label,companion{open,side,path}} on FOUR
#      real fixtures: a board (.vkd), a sheet (.SchDoc), a drawing (.dxf), and the
#      board again in 3D. The doc/view/label are asserted, the object is printed
#      verbatim.
#   2. The pane switch is reversible through the SAME verb the chip's menu and the
#      View menu call (view3d on/off) — the label follows it back to PCB.
#   3. The chip is CLICKED under Xvfb (no window manager: a click works, a
#      shortcut does not) and the status bar + the open navigation menu are
#      captured; the text of the chip is read back, not eyeballed.
#
# Usage:  xvfb-run -a -s "-screen 0 1600x1000x24" env QT_QPA_PLATFORM=xcb \
#             scripts/gui-mode-chip-proof.sh
# (1600 wide: the window is 1400 px, and the status bar's right end — the 3D and
# mm buttons — is off a 1280 screen; measured on the first run.)
# Never starts the GUI outside xvfb-run unless DISPLAY is set on purpose.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
OUT=${MODE_PROOF_OUT:-/tmp/mode-chip-proof}
mkdir -p "$OUT"

UNIT="vikicad-mode-$$"
export VIKICAD_SOCKET="vikicad-mode-$$"
FAIL=0
PASS=0
record() { # record PASS|FAIL <label> <detail>
    local verdict=$1 label=$2 detail=$3
    printf '%-4s %-42s %s\n' "$verdict" "$label" "$detail"
    if [ "$verdict" = PASS ]; then PASS=$((PASS + 1)); else FAIL=$((FAIL + 1)); fi
}
die() { record FAIL "$1" "$2"; exit 1; }

cleanup() {
    systemctl --user stop "$UNIT" >/dev/null 2>&1
    systemctl --user reset-failed "$UNIT" >/dev/null 2>&1
}
trap cleanup EXIT

# ---- fixtures ---------------------------------------------------------------
BOARD="$OUT/board.vkd"
SHEET="$HOME/computer/sch-ref/S5M0PCBA1.SchDoc"
DXF="$OUT/drawing.dxf"

[ -x "$CLI" ] || die binaries "missing $CLI"
[ -x "$GUI" ] || die binaries "missing $GUI"
if [ ! -f "$BOARD" ]; then
    "$CLI" open "$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc" --save-as "$BOARD" >/dev/null 2>&1 \
        || die fixture "could not build $BOARD from the Altium board"
fi
if [ ! -f "$DXF" ]; then
    "$CLI" new --exec "RECT 0,0 40,30" --save-as "$OUT/drawing.vkd" >/dev/null 2>&1 \
        || die fixture "could not build the drawing"
    "$CLI" export "$OUT/drawing.vkd" "$DXF" >/dev/null 2>&1 \
        || die fixture "could not export $DXF"
fi
[ -f "$SHEET" ] || die fixture "missing sheet fixture $SHEET"
record PASS fixtures "board.vkd + S5M0PCBA1.SchDoc + drawing.dxf"

# ---- GUI as its own systemd unit, on its own socket -------------------------
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die gui-start "systemd-run failed"
for _ in $(seq 1 50); do
    if "$CLI" connect ping 2>/dev/null | grep -q '"pong":true'; then break; fi
    sleep 0.2
done
"$CLI" connect ping >/dev/null 2>&1 || die gui-ping "no answer on $VIKICAD_SOCKET"
MAINPID=$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)
SOCK_OWNER=$(ss -xlp 2>/dev/null | grep -- "/tmp/$VIKICAD_SOCKET" \
             | grep -o 'pid=[0-9]*' | head -1 | cut -d= -f2)
if [ -z "$MAINPID" ] || [ "$MAINPID" = 0 ] || [ "$MAINPID" != "$SOCK_OWNER" ]; then
    die gui-ping "socket owned by '${SOCK_OWNER:-none}', unit MainPID '$MAINPID' — refusing"
fi
record PASS gui-ping "private socket, PID $MAINPID"

jget() { python3 -c "import sys,json;d=json.load(sys.stdin);print(eval(sys.argv[1]))" "$1" 2>/dev/null; }
ui() { "$CLI" connect query ui 2>/dev/null; }
mode_of() { ui | jget "json.dumps(d['result']['mode'], sort_keys=True, ensure_ascii=False)"; }
field() { ui | jget "d['result']['mode'][$1]"; }

# The window title, READ from X (not guessed from the code): deliverable 3 of the
# card is the title format, and the title bar has no WM chrome under Xvfb.
WID=""
title() {
    [ -n "$WID" ] || WID=$(xdotool search --onlyvisible --name 'VikiCAD' 2>/dev/null | head -1)
    [ -n "$WID" ] && xdotool getwindowname "$WID" 2>/dev/null
}

# expect <fixture> <path> <doc> <view> <label> <title-prefix>
expect() {
    local name=$1 path=$2 doc=$3 view=$4 label=$5 want_title=$6
    local opened; opened=$("$CLI" connect open "$path" 2>&1)
    if ! printf '%s' "$opened" | grep -q '"ok": *true'; then
        record FAIL "$name open" "$opened"
        return
    fi
    local raw; raw=$(mode_of)
    local mdoc mview mlabel
    mdoc=$(field "'doc'"); mview=$(field "'view'"); mlabel=$(field "'label'")
    printf '     %-10s %s\n' "$name" "$raw"
    if [ "$mdoc" = "$doc" ] && [ "$mview" = "$view" ] && [ "$mlabel" = "$label" ]; then
        record PASS "$name mode" "doc=$mdoc view=$mview label=$mlabel"
    else
        record FAIL "$name mode" "got doc=$mdoc view=$mview label=$mlabel, want $doc/$view/$label"
    fi
    local got_title; got_title=$(title)
    case "$got_title" in
        "$want_title"*) record PASS "$name title" "\"$got_title\"" ;;
        *) record FAIL "$name title" "got \"$got_title\", want \"$want_title…\"" ;;
    esac
}

expect board    "$BOARD" pcb       2d PCB      "VikiCAD — PCB — board.vkd"
expect sheet    "$SHEET" schematic 2d SCHÉMA   "VikiCAD — SCHÉMA — S5M0PCBA1.SchDoc"
expect drawing  "$DXF"   drawing   2d DESSIN   "VikiCAD — DESSIN — drawing.dxf"
expect board2d  "$BOARD" pcb       2d PCB      "VikiCAD — PCB — board.vkd"
# The companion is closed on all four, and the object says so instead of omitting key.
COMP=$(ui | jget "json.dumps(d['result']['mode']['companion'], sort_keys=True)")
if [ "$COMP" = '{"open": false, "path": "", "side": ""}' ]; then
    record PASS companion-closed "$COMP"
else
    record FAIL companion-closed "$COMP"
fi

# ---- 3D: the SAME switch the chip's menu and View menu call -----------------
"$CLI" connect view3d on >/dev/null 2>&1
raw=$(mode_of); printf '     %-10s %s\n' "board3d" "$raw"
if [ "$(field "'view'")" = "3d" ] && [ "$(field "'label'")" = "3D — PCB" ]; then
    record PASS "board3d mode" "doc=pcb view=3d label=3D — PCB"
else
    record FAIL "board3d mode" "$raw"
fi
got_title=$(title)
case "$got_title" in
    "VikiCAD — 3D — PCB — board.vkd"*) record PASS "board3d title" "\"$got_title\"" ;;
    *) record FAIL "board3d title" "got \"$got_title\"" ;;
esac
"$CLI" connect view3d off >/dev/null 2>&1
if [ "$(field "'view'")" = "2d" ] && [ "$(field "'label'")" = "PCB" ]; then
    record PASS "back to 2d" "view=2d label=PCB"
else
    record FAIL "back to 2d" "$(mode_of)"
fi

# ---- the chip on screen: read its text, click it, capture -------------------
CHIP=$(ui | jget "json.dumps(d['result']['modeChipRect'], sort_keys=True)")
[ -n "$CHIP" ] || die chip-rect "no modeChipRect in query ui"
CX=$(ui | jget "d['result']['modeChipRect']['x'] + d['result']['modeChipRect']['w']//2")
CY=$(ui | jget "d['result']['modeChipRect']['y'] + d['result']['modeChipRect']['h']//2")
CB=$(ui | jget "d['result']['modeChipRect']['y'] + d['result']['modeChipRect']['h']")
record PASS chip-rect "$CHIP (click at $CX,$CY)"

grab() { # grab <file>
    ffmpeg -loglevel error -y -f x11grab -i "$DISPLAY" -frames:v 1 "$1" \
        || die capture "ffmpeg x11grab failed on $DISPLAY"
}

xdotool mousemove "$CX" "$CY" click 1
sleep 0.6
grab "$OUT/mode-menu-open.png" || true
python3 - "$OUT/mode-menu-open.png" "$OUT/mode-menu-crop.png" "$CY" <<'PY'
import sys
from PIL import Image
src, dst, cy = sys.argv[1], sys.argv[2], int(sys.argv[3])
im = Image.open(src)
# The status bar sits at the bottom; the open menu grows UP from the chip, so
# keep everything from the menu's top to the window's bottom edge, cropped to
# the right-hand half (the chip is a permanent widget on the right).
w, h = im.size
top = max(0, cy - 220)
box = (w // 2, top, w, h)
im.crop(box).resize(((box[2] - box[0]) * 2, (box[3] - box[1]) * 2), Image.LANCZOS).save(dst)
print(f"crop {box} -> {dst}")
PY
record PASS capture "$OUT/mode-menu-crop.png"

# Close the menu (Escape would be a synthetic key: Qt ignores those without a WM;
# a click far away is a real input event).
xdotool mousemove 200 200 click 1
sleep 0.3
grab "$OUT/window.png" || true
python3 - "$OUT/window.png" "$OUT/statusbar.png" "$CB" <<'PY'
import sys
from PIL import Image
src, dst, bottom = sys.argv[1], sys.argv[2], int(sys.argv[3])
im = Image.open(src)
w, h = im.size
# Crop the STATUS BAR row itself, located from the chip rect query ui returned
# (the window is not the whole screen: cropping the screen's last 34 rows gave a
# black strip — measured). Two more rows each side keep the frame legible.
box = (0, max(0, bottom - 39), w, min(h, bottom + 3))
im.crop(box).resize(((box[2] - box[0]) * 2, (box[3] - box[1]) * 2), Image.LANCZOS).save(dst)
print(f"statusbar {box} -> {dst}")
PY
record PASS capture "$OUT/statusbar.png"

echo
echo "mode-chip-proof: $PASS pass, $FAIL fail — raw output above, captures in $OUT"
[ "$FAIL" -eq 0 ]
