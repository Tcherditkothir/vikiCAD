#!/usr/bin/env bash
# t_bd5a0302 — the CRASH GESTURE, replayed headless (coredump 3246119).
#
# Lex: « je ne peux toujours pas en ouvrir deux en même temps… pire si j'essaie le
# logiciel se ferme ». The coredump names the path: File>Open with TWO DOCUMENTS
# selected -> MainWindow::loadGerberKitFiles (routing by CARDINALITY) -> refusal
# modal raised on top of the native KIO file picker -> KJob::kill on freed memory
# -> SIGSEGV.
#
# This harness drives the SAME gesture through the verb a headless agent calls
# (`connect open PATH PATH`, the IPC face of File>Open's multi-selection) on the
# RELEASE binary the desktop launcher runs, and reads the outcome from the window
# itself:
#
#   1. `connect open S5M0PCBA1.PcbDoc S5M0PCBA1.SchDoc` -> ONE call, TWO tabs
#      (modes pcb/schematic, both carrying entities), the untitled document
#      untouched. Before the card this call went to the Gerber kit importer.
#   2. the same call with one unreadable member -> the good document opens, the
#      bad one is REFUSED BY NAME in the command bar (no modal: a modal would
#      block this harness forever), and the refusal adds NO tab.
#   3. the process is the SAME one at the end (unit MainPID unchanged): the
#      gesture that used to take the process down does not.
# Plus a capture of the whole window with the tab bar visible.
#
# Usage:  xvfb-run -a -s "-screen 0 1600x1000x24" env QT_QPA_PLATFORM=xcb \
#             scripts/gui-open-multi-proof.sh
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI=${VIKICAD_PROOF_CLI:-$ROOT/build/release/cli/vikicad-cli}
GUI=${VIKICAD_PROOF_GUI:-$ROOT/build/release/gui/vikicad}
OUT=${OPEN_MULTI_PROOF_OUT:-/tmp/open-multi-proof}
mkdir -p "$OUT"

UNIT="vikicad-open-multi-$$"
export VIKICAD_SOCKET="vikicad-open-multi-$$"
FAIL=0
PASS=0
record() { # record PASS|FAIL <label> <detail>
    local verdict=$1 label=$2 detail=$3
    printf '%-4s %-30s %s\n' "$verdict" "$label" "$detail"
    if [ "$verdict" = PASS ]; then PASS=$((PASS + 1)); else FAIL=$((FAIL + 1)); fi
}
die() { record FAIL "$1" "$2"; exit 1; }

cleanup() {
    systemctl --user stop "$UNIT" >/dev/null 2>&1
    systemctl --user reset-failed "$UNIT" >/dev/null 2>&1
}
trap cleanup EXIT

# ---- fixtures: the pair Lex named, plus one file nothing can read ----------
BOARD="$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc"
SHEET="$HOME/computer/sch-ref/S5M0PCBA1.SchDoc"
JUNK="$OUT/notes.xyz"
printf 'not a CAD file\n' > "$JUNK"

[ -x "$CLI" ] || die binaries "missing $CLI"
[ -x "$GUI" ] || die binaries "missing $GUI"
[ -f "$BOARD" ] && [ -f "$SHEET" ] || die fixtures "missing the S5M0 board or sheet under ~/computer"
record PASS binaries "$(basename "$(dirname "$GUI")")/vikicad $(date -r "$GUI" +%F_%H:%M)"

# ---- GUI as its own systemd unit, on its own socket ------------------------
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die gui-start "systemd-run failed"
for _ in $(seq 1 60); do
    if "$CLI" connect ping 2>/dev/null | grep -q '"pong": *true'; then break; fi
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
ntabs() { ui | jget "len(d['result']['tabs'])"; }
active() { ui | jget "d['result']['activeTab']"; }
tab_field() { # tab_field <index> <key>
    ui | jget "d['result']['tabs'][$1]['$2']"
}
logtail() { ui | jget "' | '.join(d['result']['log'][-$1:])"; }

[ "$(ntabs)" = 1 ] || die baseline "the window should start with ONE document, got $(ntabs)"
record PASS baseline "1 document (untitled) avant le geste"

# ---- 1. the gesture: ONE open call, TWO documents --------------------------
opened=$("$CLI" connect open "$BOARD" "$SHEET" 2>&1)
printf '     %s\n' "$opened"
printf '%s' "$opened" | grep -q '"ok": *true' || die open-two "$opened"
if [ "$(ntabs)" = 3 ] && [ "$(active)" = 2 ]; then
    record PASS two-documents "tabs=3, actif=2 (le schéma)"
else
    record FAIL two-documents "tabs=$(ntabs) actif=$(active)"
fi
summary=$(ui | jget "json.dumps([(t['mode'],t['entities'],t['title']) for t in d['result']['tabs']], ensure_ascii=False)")
printf '     tabs: %s\n' "$summary"
if [ "$(tab_field 1 mode)" = pcb ] && [ "$(tab_field 2 mode)" = schematic ] \
   && [ "$(tab_field 2 title)" = S5M0PCBA1.SchDoc ] \
   && [ "$(tab_field 1 entities)" -gt 0 ] && [ "$(tab_field 2 entities)" -gt 0 ] \
   && [ "$(tab_field 0 entities)" = 0 ]; then
    record PASS tab-descriptors "pcb $(tab_field 1 entities) entités / schematic $(tab_field 2 entities) entités"
else
    record FAIL tab-descriptors "$summary"
fi

# ---- capture: the whole window, tab bar included ---------------------------
ffmpeg -loglevel error -y -f x11grab -i "$DISPLAY" -frames:v 1 "$OUT/two-tabs.png" \
    || die capture "ffmpeg x11grab failed on $DISPLAY"
record PASS capture "$OUT/two-tabs.png"

# ---- 2. the refusal that used to be a modal --------------------------------
before=$(ntabs)
mixed=$("$CLI" connect open "$BOARD" "$JUNK" 2>&1)
printf '     %s\n' "$mixed"
printf '%s' "$mixed" | grep -q '"ok": *true' \
    || die open-mixed "the good document must still open: $mixed"
after=$(ntabs)
if [ "$after" -eq $((before + 1)) ]; then
    record PASS refusal-adds-nothing "tabs $before -> $after (un seul onglet pour deux fichiers)"
else
    record FAIL refusal-adds-nothing "tabs $before -> $after"
fi
if logtail 8 | grep -q "unsupported file type: .*notes.xyz"; then
    record PASS refusal-named "$(logtail 1)"
else
    record FAIL refusal-named "$(logtail 8)"
fi

# ---- 3. no crash: the SAME process is still serving -----------------------
NOWPID=$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)
STATE=$(systemctl --user is-active "$UNIT")
if [ "$NOWPID" = "$MAINPID" ] && [ "$STATE" = active ] \
   && "$CLI" connect ping 2>/dev/null | grep -q '"pong": *true'; then
    record PASS no-crash "MainPID $NOWPID inchangé, unité $STATE — le geste ne tue plus le processus"
else
    record FAIL no-crash "MainPID '$NOWPID' vs '$MAINPID', unité '$STATE'"
fi

echo
echo "open-multi-proof: $PASS pass, $FAIL fail — capture in $OUT"
[ "$FAIL" -eq 0 ]
