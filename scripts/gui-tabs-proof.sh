#!/usr/bin/env bash
# t_f8cdf536 — proof of the DOCUMENT TABS, headless (option A chosen by Lex).
#
# Lex: « je ne peux pas ouvrir deux fichiers en même temps (un schéma et son PCB
# associé par exemple), sauf gerbers ». The window now opens each document in a
# TAB; this harness proves it with the verbs a headless agent can call, on the
# REAL pair (S5M0PCBA1 board + its schematic):
#
#   1. `tab open BOARD.vkd` then `tab open S5M0PCBA1.SchDoc` -> TWO tabs, the
#      second active; `query ui` publishes index/active/path/title/modified/mode
#      AND the chords the window installed (read from the keymap table).
#   2. away and back (`tab activate 0` -> `1` -> `0`): the SELECTION and the
#      CAMERA (centre + px/mm) come back — the tab did not re-fit.
#   3. a MODIFIED tab (the .SchDoc import exists nowhere as a .vkd) refuses to
#      close over IPC with its reason — no dialog, nothing discarded.
#   4. the saved board tab closes, the bar disappears again (one document = no
#      navigation to do).
# Plus a capture of the window with the two tabs visible.
#
# Usage:  xvfb-run -a -s "-screen 0 1600x1000x24" env QT_QPA_PLATFORM=xcb \
#             scripts/gui-tabs-proof.sh
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
OUT=${TABS_PROOF_OUT:-/tmp/tabs-proof}
mkdir -p "$OUT"

UNIT="vikicad-tabs-$$"
export VIKICAD_SOCKET="vikicad-tabs-$$"
FAIL=0
PASS=0
record() { # record PASS|FAIL <label> <detail>
    local verdict=$1 label=$2 detail=$3
    printf '%-4s %-34s %s\n' "$verdict" "$label" "$detail"
    if [ "$verdict" = PASS ]; then PASS=$((PASS + 1)); else FAIL=$((FAIL + 1)); fi
}
die() { record FAIL "$1" "$2"; exit 1; }

cleanup() {
    systemctl --user stop "$UNIT" >/dev/null 2>&1
    systemctl --user reset-failed "$UNIT" >/dev/null 2>&1
}
trap cleanup EXIT

# ---- fixtures (the real S5M0 pair) -------------------------------------------
BOARD="$OUT/board.vkd"
SHEET="$HOME/computer/sch-ref/S5M0PCBA1.SchDoc"
PCBDOC="$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc"

[ -x "$CLI" ] || die binaries "missing $CLI"
[ -x "$GUI" ] || die binaries "missing $GUI"
[ -f "$SHEET" ] && [ -f "$PCBDOC" ] || die fixtures "missing the S5M0 sheet or board under ~/computer"
if [ ! -f "$BOARD" ]; then
    "$CLI" open "$PCBDOC" --save-as "$BOARD" >/dev/null 2>&1 \
        || die fixture "could not build $BOARD from the Altium board"
fi
record PASS fixtures "board.vkd + S5M0PCBA1.SchDoc (the pair Lex named)"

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

jget() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)" 2>/dev/null; }
ui() { "$CLI" connect query ui 2>/dev/null; }
tabs_json() { "$CLI" connect tab list 2>/dev/null; }
ntabs() { tabs_json | jget "len(d['result']['tabs'])"; }
active() { ui | jget "d['result']['activeTab']"; }
mode_doc() { ui | jget "d['result']['mode']['doc']"; }
logtail() { ui | jget "' | '.join(d['result']['log'][-$1:])"; }

WID=""
title() {
    [ -n "$WID" ] || WID=$(xdotool search --onlyvisible --name 'VikiCAD' 2>/dev/null | head -1)
    [ -n "$WID" ] && xdotool getwindowname "$WID" 2>/dev/null
}

# ---- 1. two real documents, two tabs ----------------------------------------
opened=$("$CLI" connect tab open "$BOARD" 2>&1)
printf '     %s\n' "$opened"
printf '%s' "$opened" | grep -q '"ok": *true' || die board-open "$opened"
opened=$("$CLI" connect tab open "$SHEET" 2>&1)
printf '     %s\n' "$opened"
printf '%s' "$opened" | grep -q '"ok": *true' || die sheet-open "$opened"

# The window starts with ONE empty document (tab 0, "untitled"): close it (it is
# unmodified, so the guard has nothing to say) so the two REAL documents are the
# whole strip — and the indices below are the natural 0 = board, 1 = sheet.
"$CLI" connect tab close 0 >/dev/null 2>&1
# Closing the ACTIVE tab brings the neighbour at the same index forward; put the
# schematic back in front (it is Lex's own example, and the capture shows it).
"$CLI" connect tab activate 1 >/dev/null 2>&1

if [ "$(ntabs)" = "2" ] && [ "$(active)" = "1" ]; then
    record PASS two-tabs "2 onglets, actif = 1 (le schéma)"
else
    record FAIL two-tabs "onglets=$(ntabs) actif=$(active)"
fi

summary=$(tabs_json | jget "json.dumps([(t['index'],t['active'],t['mode'],t['title'],t['modified']) for t in d['result']['tabs']], ensure_ascii=False)")
printf '     tabs: %s\n' "$summary"
read -r t0_mode t1_mode t1_title t1_mod <<<"$(tabs_json | jget "' '.join([d['result']['tabs'][0]['mode'], d['result']['tabs'][1]['mode'], d['result']['tabs'][1]['title'], str(d['result']['tabs'][1]['modified'])])")"
if [ "$t0_mode" = "pcb" ] && [ "$t1_mode" = "schematic" ] && [ "$t1_title" = "S5M0PCBA1.SchDoc" ]; then
    record PASS tab-descriptors "mode pcb/schematic, titre S5M0PCBA1.SchDoc"
else
    record FAIL tab-descriptors "board=$t0_mode sheet=$t1_mode titre=$t1_title"
fi
# The .SchDoc import exists nowhere as a .vkd: it is modified by construction.
if [ "$t1_mod" = "True" ]; then
    record PASS import-is-modified "l'import .SchDoc porte l'astérisque"
else
    record FAIL import-is-modified "modified=$t1_mod"
fi

keys=$(ui | jget "json.dumps(d['result']['tabKeys'], sort_keys=True)")
if [ "$keys" = '{"doc.tab.close": "Ctrl+F4", "doc.tab.next": "Ctrl+Tab", "doc.tab.prev": "Ctrl+Shift+Tab"}' ]; then
    record PASS tab-keys "Ctrl+Tab / Ctrl+Shift+Tab / Ctrl+F4 (table keymap)"
else
    record FAIL tab-keys "$keys"
fi
bar=$(ui | jget "d['result']['tabBarVisible']")
[ "$bar" = "True" ] && record PASS tabbar-visible "la barre est visible à deux documents" \
                     || record FAIL tabbar-visible "tabBarVisible=$bar"

# ---- capture: the window with the two tabs (the schematic in front) --------
grab() { # grab <file>
    ffmpeg -loglevel error -y -f x11grab -i "$DISPLAY" -frames:v 1 "$1" \
        || die capture "ffmpeg x11grab failed on $DISPLAY"
}
grab "$OUT/two-tabs.png"
record PASS capture "$OUT/two-tabs.png"

# ---- 2. away and back: selection + camera come back ------------------------
"$CLI" connect tab activate 0 >/dev/null 2>&1
[ "$(mode_doc)" = "pcb" ] || die activate-board "mode.doc=$(mode_doc) au lieu de pcb"
title_now=$(title)
case "$title_now" in
    "VikiCAD — PCB — board.vkd"*) record PASS activate-board "titre : \"$title_now\"" ;;
    *) record FAIL activate-board "got \"$title_now\"" ;;
esac

ID=$("$CLI" connect query entities 2>/dev/null \
     | jget "d['result']['entities'][0]['id']")
[ -n "$ID" ] || die board-entity "the saved board carries no entity"
"$CLI" connect exec "SELECT $ID" >/dev/null 2>&1
sel_before=$(ui | jget "len(d['result']['selection'])")
# The camera is read from `query view` (centre + px/mm): `query ui` does not
# publish the world->screen map, `query view` does.
view_before=$("$CLI" connect query view 2>/dev/null | jget "'%.9f|%.9f|%.9f' % (d['result']['view']['pixels_per_mm'], d['result']['view']['center']['x'], d['result']['view']['center']['y'])")
[ "$sel_before" = "1" ] || die selection "$sel_before selected instead of 1"
record PASS selection-made "1 entité sélectionnée sur le board"

"$CLI" connect tab activate 1 >/dev/null 2>&1
[ "$(mode_doc)" = "schematic" ] || die activate-sheet "mode.doc=$(mode_doc) au lieu de schematic"
record PASS activate-sheet "le schéma est devant"

back=$("$CLI" connect tab activate 0 2>&1)
printf '     %s\n' "$(printf '%s' "$back" | head -c 260)"
sel_back=$(ui | jget "len(d['result']['selection'])")
view_back=$("$CLI" connect query view 2>/dev/null | jget "'%.9f|%.9f|%.9f' % (d['result']['view']['pixels_per_mm'], d['result']['view']['center']['x'], d['result']['view']['center']['y'])")
if [ "$sel_back" = "1" ] && [ "$view_back" = "$view_before" ]; then
    record PASS round-trip "sélection 1 + cadrage $view_back (identique)"
else
    record FAIL round-trip "sélection $sel_back, cadrage $view_back vs $view_before"
fi

# ---- 3. a modified tab refuses to close over IPC ---------------------------
"$CLI" connect tab activate 1 >/dev/null 2>&1
refused=$("$CLI" connect tab close 1 2>&1)
printf '     %s\n' "$refused"
msg=$(printf '%s' "$refused" | jget "d['error']['message']")
case "$msg" in
    *"has unsaved changes"*)
        [ "$(ntabs)" = "2" ] \
            && record PASS close-refused "$msg" \
            || record FAIL close-refused "l'onglet a été fermé malgré le refus ($(ntabs))" ;;
    *) record FAIL close-refused "got \"$msg\"" ;;
esac

# ---- 4. the saved board closes; one document = no bar ----------------------
"$CLI" connect tab close 0 >/dev/null 2>&1
if [ "$(ntabs)" = "1" ] && [ "$(ui | jget "d['result']['tabBarVisible']")" = "False" ]; then
    record PASS close-saved "1 onglet restant, barre masquée"
else
    record FAIL close-saved "onglets=$(ntabs) barre=$(ui | jget "d['result']['tabBarVisible']")"
fi
logtail 6 | grep -q 'tab: closed' \
    && record PASS close-log "$(logtail 1)" \
    || record FAIL close-log "$(logtail 6)"

echo
echo "tabs-proof: $PASS pass, $FAIL fail — raw output above, capture in $OUT"
[ "$FAIL" -eq 0 ]
