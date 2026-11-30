#!/usr/bin/env bash
# PCB-C1 — the conflict modes (Altium's Shift+R), proven in the real GUI headless.
#
#   scripts/pcb-c1-conflict-gui.sh [build-dir]        (default: build/debug)
#
# What it proves, and what it deliberately does not:
#
#   1. the Route menu carries Altium's Shift+R entry and it is ENABLED. The menu
#      is built from the keymap table (cmd/Keymap.cpp), so a row appearing there
#      is the shipped table speaking — before PCB-C1 that row was a declared GAP
#      ("no push-and-shove and no walkaround");
#   2. a route laid WITH a conflict mode reports that mode, and `query ui` reads
#      it back from the command-bar history: the mode is observable from outside
#      the window, without a screenshot;
#   3. one UNDO takes the whole route back (the document digest is identical).
#
# It does NOT type Shift+R. Under Xvfb there is no window manager, so
# XGetInputFocus returns "the focused window of 1" and Qt never makes the window
# active: a synthetic X key reaches no shortcut (measured 2026-11-30, twice).
# The chain key -> action (`Shift+R` -> pcb.route.conflict) is asserted by
# tests/test_pcb_pushshove.cpp, action -> keyword is one line in
# CanvasWidget::routeGestureAction, and what that keyword does (including the
# prompt that carries the mode) is asserted in the same test file.
set -u
cd "$(dirname "$0")/.." || exit 2

BUILD="${1:-build/debug}"
CLI="$BUILD/cli/vikicad-cli"
GUI_BIN="$BUILD/gui/vikicad"
BOARD=/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc
export VIKICAD_SOCKET=/tmp/vikicad-c1-gui-$$.sock
UI=/tmp/vikicad-c1-ui-$$.json
LOG=/tmp/vikicad-c1-gui-$$.log
RC=1

for f in "$CLI" "$GUI_BIN"; do
    if [ ! -x "$f" ]; then
        echo "FAIL: $f is missing — build $BUILD first"
        exit 2
    fi
done
if [ ! -f "$BOARD" ]; then
    echo "SKIP: $BOARD is not on this machine (the reference board lives outside the repo)"
    exit 0
fi

xvfb-run -a -s "-screen 0 1600x1000x24" env QT_QPA_PLATFORM=xcb "$GUI_BIN" > "$LOG" 2>&1 &
GUI=$!
trap 'kill $GUI 2>/dev/null; wait $GUI 2>/dev/null' EXIT

for _ in $(seq 1 80); do
    "$CLI" connect ping --timeout 1000 > /dev/null 2>&1 && break
    sleep 0.25
done
if ! "$CLI" connect ping --timeout 2000 > /dev/null 2>&1; then
    echo "FAIL E_CONNECT: the GUI never answered on $VIKICAD_SOCKET"
    tail -5 "$LOG"
    exit 2
fi

echo "== open the reference board"
"$CLI" connect --timeout 180000 open "$BOARD" | head -c 200; echo
DIGEST0=$("$CLI" connect query digest --timeout 30000 \
    | python3 -c 'import json,sys;d=json.load(sys.stdin);r=d.get("result",d);print(r.get("digest",""))')
echo "   digest before: $DIGEST0"

echo "== a route laid with the conflict mode set"
"$CLI" connect --timeout 60000 exec \
    "PCBROUTE CONFLICT WALKAROUND NET NetD10_1 LAYER 1 40,40 45,40" | head -c 400; echo

echo "== what the WINDOW publishes: the Route menu and the command-bar history"
"$CLI" connect query ui --timeout 30000 > "$UI"
python3 - "$UI" <<'PY'
import json, sys
ui = json.load(open(sys.argv[1]))
r = ui.get("result", ui)
row = None
for menu in r.get("menus", []):
    for e in menu.get("entries", []):
        if "conflict" in e.get("text", "").lower():
            row = (menu.get("title"), e.get("text"), e.get("enabled"))
print("MENU_ROW:", row)
menu_ok = row is not None and "Shift+R" in (row[1] or "") and bool(row[2])
print("MENU_OK:", bool(menu_ok))
log = "\n".join(r.get("log", []))
print("LOG_MODES:", [ln for ln in log.splitlines() if "conflict" in ln.lower()])
log_ok = "conflict   WALKAROUND" in log
print("LOG_OK:", log_ok)
sys.exit(0 if (menu_ok and log_ok) else 1)
PY
UIRC=$?
echo "ui rc=$UIRC"

echo "== one UNDO takes the whole route back"
"$CLI" connect --timeout 60000 exec "UNDO" > /dev/null
DIGEST1=$("$CLI" connect query digest --timeout 30000 \
    | python3 -c 'import json,sys;d=json.load(sys.stdin);r=d.get("result",d);print(r.get("digest",""))')
echo "   digest after UNDO: $DIGEST1"
UNDO_OK=0
[ "$DIGEST0" = "$DIGEST1" ] && UNDO_OK=1
echo "UNDO_RESTORES=$UNDO_OK"

[ "$UIRC" = 0 ] && [ "$UNDO_OK" = 1 ] && RC=0
echo "RESULT rc=$RC"
exit $RC
