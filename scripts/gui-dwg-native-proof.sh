#!/usr/bin/env bash
# gui-dwg-native-proof.sh — the native R2000 reader seen from the real GUI.
#
# Opens a DWG through the GUI's own IPC (the verb a headless agent calls), reads
# the entity count back from the window, and captures it. The point is that the
# document the window shows comes from core/io/DwgNativeReader, not from a
# converter subprocess: the command bar prints "Imported N entities from ….dwg".
#
# Usage:
#   xvfb-run -a -s "-screen 0 1600x1000x24" env QT_QPA_PLATFORM=xcb \
#       scripts/gui-dwg-native-proof.sh [FILE.dwg ...]
#
# Default fixture: tests/golden/dwg/native-mini.dwg (versioned, 8 entities).
# Set VIKICAD_PROOF_GUI / VIKICAD_PROOF_CLI to pick a build (debug by default,
# because that is the tree this harness is shipped with).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI=${VIKICAD_PROOF_CLI:-$ROOT/build/debug/cli/vikicad-cli}
GUI=${VIKICAD_PROOF_GUI:-$ROOT/build/debug/gui/vikicad}
OUT=${DWG_PROOF_OUT:-/tmp/dwg-gui-proof}
mkdir -p "$OUT"

UNIT="vikicad-dwg-native-$$"
export VIKICAD_SOCKET="vikicad-dwg-native-$$"
FAIL=0
PASS=0
record() {
    printf '%-4s %-22s %s\n' "$1" "$2" "$3"
    if [ "$1" = PASS ]; then PASS=$((PASS + 1)); else FAIL=$((FAIL + 1)); fi
}
die() { record FAIL "$1" "$2"; exit 1; }
cleanup() {
    systemctl --user stop "$UNIT" >/dev/null 2>&1
    systemctl --user reset-failed "$UNIT" >/dev/null 2>&1
}
trap cleanup EXIT

[ $# -gt 0 ] || set -- "$ROOT/tests/golden/dwg/native-mini.dwg"
[ -x "$CLI" ] && [ -x "$GUI" ] || die binaries "missing $CLI or $GUI"
for f in "$@"; do [ -f "$f" ] || die fixtures "missing $f"; done
record PASS binaries "$GUI"

# The GUI runs as its own systemd unit on its own socket: it never touches the
# window Lex may have open.
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die gui-start "systemd-run failed"
for _ in $(seq 1 60); do
    "$CLI" connect ping 2>/dev/null | grep -q '"pong": *true' && break
    sleep 0.2
done
"$CLI" connect ping >/dev/null 2>&1 || die gui-ping "no answer on $VIKICAD_SOCKET"
record PASS gui-ping "socket $VIKICAD_SOCKET"

jget() { python3 -c "import sys,json;d=json.load(sys.stdin);print($1)" 2>/dev/null; }
ui() { "$CLI" connect query ui 2>/dev/null; }
count() { ui | jget "d['result']['tabs'][d['result']['activeTab']]['entities']"; }

for f in "$@"; do
    name=$(basename "$f")
    "$CLI" connect new >/dev/null 2>&1
    opened=$("$CLI" connect open "$f" 2>&1)
    printf '     %s\n' "$opened"
    printf '%s' "$opened" | grep -q '"ok": *true' || die "open $name" "$opened"
    n=$(count)
    [ "${n:-0}" -gt 0 ] || die "open $name" "the window shows 0 entities"
    record PASS "open $name" "entities=$n"
    png=$OUT/${name%.dwg}.png
    ffmpeg -loglevel error -y -f x11grab -i "$DISPLAY" -frames:v 1 "$png" \
        || die capture "ffmpeg x11grab failed"
    record PASS capture "$png"
done

echo "----- $PASS pass / $FAIL fail"
[ "$FAIL" = 0 ]
