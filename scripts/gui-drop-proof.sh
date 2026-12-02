#!/usr/bin/env bash
# t_59a9787d — proof of the FILE DRAG-AND-DROP, headless.
#
# Lex: « le drag-drop en sch… ça marche juste pas ». The window never called
# setAcceptDrops(), so Qt refused every payload. The gesture is now wired, and
# this harness proves it through the verb a headless agent can call:
#
#   1. `connect drop SHEET` while a real board is open -> the COMPANION pane
#      opens (mode.companion.open/side/path), the board stays the document.
#   2. `connect drop DRAWING.vkd` -> the document is REPLACED (mode.doc, title
#      read from X, not from the code).
#   3. `connect drop` on THREE real Gerber files of S5M0PCBA -> ONE document,
#      one layer per file (query layers = 3).
#   4. a file nothing can open -> the verb answers an ERROR and the command bar
#      names the refusal ("drop: … → refusé") — never a silence.
#   5. a document with unsaved changes -> the SAME guard File>Open uses refuses
#      the replacement (headless: it says why, it does not pop a dialog).
# Plus a capture of the two panes side by side (the drop's visible result).
#
# Usage:  xvfb-run -a -s "-screen 0 1600x1000x24" env QT_QPA_PLATFORM=xcb \
#             scripts/gui-drop-proof.sh
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
OUT=${DROP_PROOF_OUT:-/tmp/drop-proof}
mkdir -p "$OUT"

UNIT="vikicad-drop-$$"
export VIKICAD_SOCKET="vikicad-drop-$$"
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

# ---- fixtures (real Altium board + sheet, real Gerber kit) -------------------
BOARD="$OUT/board.vkd"
DRAWING="$OUT/drawing.vkd"
SHEET="$HOME/computer/sch-ref/S5M0PCBA1.SchDoc"
KIT="$HOME/computer/pcb-ref/S5M0PCBA"
GTL="$KIT/S5M0PCBA1.GTL"
GBL="$KIT/S5M0PCBA1.GBL"
GTS="$KIT/S5M0PCBA1.GTS"
JUNK="$OUT/notes.xyz"

[ -x "$CLI" ] || die binaries "missing $CLI"
[ -x "$GUI" ] || die binaries "missing $GUI"
[ -f "$SHEET" ] && [ -f "$GTL" ] && [ -f "$GBL" ] && [ -f "$GTS" ] \
    || die fixtures "missing the S5M0 sheet or Gerber kit under ~/computer"
if [ ! -f "$BOARD" ]; then
    "$CLI" open "$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc" --save-as "$BOARD" \
        >/dev/null 2>&1 || die fixture "could not build $BOARD from the Altium board"
fi
if [ ! -f "$DRAWING" ]; then
    "$CLI" new --exec "RECT 0,0 40,30" --save-as "$DRAWING" >/dev/null 2>&1 \
        || die fixture "could not build the drawing"
fi
printf 'not a CAD file\n' >"$JUNK"
record PASS fixtures "board.vkd + S5M0PCBA1.SchDoc + GTL/GBL/GTS + drawing.vkd"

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
mode_doc() { ui | jget "d['result']['mode']['doc']"; }
field() { ui | jget "d['result']['mode']$1"; }
logtail() { ui | jget "' | '.join(d['result']['log'][-$1:])"; }
layers() { "$CLI" connect query layers 2>/dev/null | jget "len(d['result']['layers'])"; }

WID=""
title() {
    [ -n "$WID" ] || WID=$(xdotool search --onlyvisible --name 'VikiCAD' 2>/dev/null | head -1)
    [ -n "$WID" ] && xdotool getwindowname "$WID" 2>/dev/null
}

# ---- 1. the real board is open; dropping the real SHEET opens the companion --
opened=$("$CLI" connect open "$BOARD" 2>&1)
printf '%s' "$opened" | grep -q '"ok": *true' || die board-open "$opened"
[ "$(mode_doc)" = "pcb" ] || die board-open "mode.doc=$(mode_doc)"
record PASS board-open "mode.doc=pcb"

dropped=$("$CLI" connect drop "$SHEET" 2>&1)
printf '     %s\n' "$dropped"
msg=$(printf '%s' "$dropped" | jget "d['result']['message']")
if [ "$msg" = "drop: 1 fichier → compagnon (sheet) — S5M0PCBA1.SchDoc" ]; then
    record PASS companion-message "$msg"
else
    record FAIL companion-message "got \"$msg\""
fi
comp=$(ui | jget "json.dumps(d['result']['mode']['companion'], sort_keys=True, ensure_ascii=False)")
if [ "$(field "['companion']['open']")" = "True" ] \
   && [ "$(field "['companion']['side']")" = "sheet" ] \
   && [ "$(field "['companion']['path']")" = "$SHEET" ] \
   && [ "$(mode_doc)" = "pcb" ]; then
    record PASS companion-open "$comp (primary still pcb)"
else
    record FAIL companion-open "$comp"
fi
got_title=$(title)
case "$got_title" in
    "VikiCAD — PCB — board.vkd"*) record PASS companion-title "\"$got_title\"" ;;
    *) record FAIL companion-title "got \"$got_title\"" ;;
esac

grab() { # grab <file>
    ffmpeg -loglevel error -y -f x11grab -i "$DISPLAY" -frames:v 1 "$1" \
        || die capture "ffmpeg x11grab failed on $DISPLAY"
}
grab "$OUT/companion-two-panes.png"
record PASS capture "$OUT/companion-two-panes.png"

# ---- 2. a .vkd dropped while the board is open REPLACES the document ---------
dropped=$("$CLI" connect drop "$DRAWING" 2>&1)
printf '     %s\n' "$dropped"
printf '%s' "$dropped" | grep -q '"ok": *true' || record FAIL replace-drop "$dropped"
if [ "$(mode_doc)" = "drawing" ]; then
    record PASS replace-document "mode.doc=$(mode_doc)"
else
    record FAIL replace-document "mode.doc=$(mode_doc)"
fi
got_title=$(title)
case "$got_title" in
    "VikiCAD — DESSIN — drawing.vkd"*) record PASS replace-title "\"$got_title\"" ;;
    *) record FAIL replace-title "got \"$got_title\"" ;;
esac
logtail 4 | grep -q 'drop: 1 fichier → drawing.vkd' \
    && record PASS replace-log "$(logtail 1)" \
    || record FAIL replace-log "$(logtail 4)"

# ---- 3. three REAL Gerber files are ONE document, one layer per file --------
dropped=$("$CLI" connect drop "$GTL" "$GBL" "$GTS" 2>&1)
printf '     %s\n' "$dropped"
printf '%s' "$dropped" | grep -q '"ok": *true' || record FAIL kit-drop "$dropped"
msg=$(printf '%s' "$dropped" | jget "d['result']['message']")
if [ "$msg" = "drop: 3 fichier(s) → un seul kit (une couche par fichier)" ]; then
    record PASS kit-message "$msg"
else
    record FAIL kit-message "got \"$msg\""
fi
count=$(layers)
if [ "$count" = "3" ]; then
    record PASS kit-one-document "query layers = 3 (GTL/GBL/GTS)"
else
    record FAIL kit-one-document "query layers = ${count:-?}"
fi
logtail 6 | grep -q 'Gerber kit: 3 file(s)' \
    && record PASS kit-log "$(logtail 1)" \
    || record FAIL kit-log "$(logtail 6)"

# ---- 4. a file nothing can open: the verb ERRORS, the command bar NAMES it ---
dropped=$("$CLI" connect drop "$JUNK" 2>&1)
printf '     %s\n' "$dropped"
if printf '%s' "$dropped" | grep -q '"error"'; then
    record PASS junk-error "$(printf '%s' "$dropped" | jget "d['error']['message']")"
else
    record FAIL junk-error "$dropped"
fi
logtail 6 | grep -q 'drop: 1 fichier(s) → refusé' \
    && record PASS junk-log "$(logtail 1)" \
    || record FAIL junk-log "$(logtail 6)"

# ---- 5. the guard: a modified document is not replaced behind the user's back -
# The kit that step 3 imported exists nowhere as a .vkd yet -> "unsaved changes".
dropped=$("$CLI" connect drop "$DRAWING" 2>&1)
printf '     %s\n' "$dropped"
msg=$(printf '%s' "$dropped" | jget "d['error']['message']")
if [ "$msg" = "the open document has unsaved changes" ]; then
    record PASS guard-modified "$msg"
else
    record FAIL guard-modified "got \"$msg\""
fi
logtail 6 | grep -q 'drop: 1 fichier(s) → annulé' \
    && record PASS guard-log "$(logtail 1)" \
    || record FAIL guard-log "$(logtail 6)"
if [ "$(layers)" = "3" ]; then
    record PASS guard-kept-document "the kit is still open (3 layers)"
else
    record FAIL guard-kept-document "layers=$(layers)"
fi

echo
echo "drop-proof: $PASS pass, $FAIL fail — raw output above, capture in $OUT"
[ "$FAIL" -eq 0 ]
