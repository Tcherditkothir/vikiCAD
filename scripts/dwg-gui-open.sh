#!/usr/bin/env bash
# dwg-gui-open.sh — DWG-C4 proof: open DWG files in the REAL GUI (not the CLI)
# and read back what the window published: dispatch kind, generation, reader,
# entity count and the summary line.
#
# The GUI is started as an instance-scoped systemd user unit with its own IPC
# socket (the gui-smoke.sh pattern): several agents build this repository on one
# machine, and a shared unit name lets one run's stop kill another's window.
#
# usage: scripts/dwg-gui-open.sh FILE.dwg [FILE.dwg...]
#   env: VIKICAD_SMOKE_UNIT (unit name), VIKICAD_DWG_GUI_TIMEOUT (seconds per
#        open, default 300 — the 75 Mo plan needs ~25 s just to read)
#
# Prints one line per file:  PASS/FAIL <file> · <dispatch> · <entities> · <msg>
# Exits non-zero on any FAIL. Always stops the unit (trap).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
UNIT="${VIKICAD_SMOKE_UNIT:-vikicad-dwggui-$$}"
OPEN_TIMEOUT="${VIKICAD_DWG_GUI_TIMEOUT:-300}"
export VIKICAD_SOCKET="vikicad-dwggui-$$"

fail=0
stop_gui() {
    systemctl --user stop "$UNIT" >/dev/null 2>&1 || true
    systemctl --user reset-failed "$UNIT" >/dev/null 2>&1 || true
}
trap stop_gui EXIT INT TERM

rpc() { # rpc <verb> [args...] — the CLI talks to the window over the IPC socket
    # The connect wait window must cover the HEAVIEST open (the 75 Mo plan needs
    # ~25 s to read): the CLI's default is 10 s and would report a false timeout.
    VIKICAD_SOCKET="$VIKICAD_SOCKET" VIKICAD_CONNECT_TIMEOUT="$((OPEN_TIMEOUT * 1000))" \
        timeout "$OPEN_TIMEOUT" "$CLI" connect "$@" 2>/dev/null
}
jget() { # $1 = JSON text, $2 = python expression over `d`; None -> empty line
    printf '%s' "$1" | python3 -c '
import json, sys
try:
    d = json.load(sys.stdin) or {}
except Exception:
    d = {}
try:
    v = eval(sys.argv[1], {"__builtins__": {}}, {"d": d, "json": json})
except Exception:
    v = None
if v is None:
    print("")
elif isinstance(v, (dict, list)):
    print(json.dumps(v))
else:
    print(v)
' "$2" 2>/dev/null
}

[[ -x "$CLI" && -x "$GUI" ]] || { echo "FAIL build: missing $CLI or $GUI"; exit 2; }

systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    ${DISPLAY:+--setenv=DISPLAY="$DISPLAY"} \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || { echo "FAIL gui-start: systemd-run failed"; exit 2; }

for _ in $(seq 1 50); do
    if [[ "$(jget "$(rpc ping)" "d['result'].get('pong')")" == "True" ]]; then break; fi
    sleep 0.2
done
[[ "$(jget "$(rpc ping)" "d['result'].get('pong')")" == "True" ]] || {
    echo "FAIL gui-ping: the window did not answer within 10 s"; exit 2; }

MAINPID="$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)"
SOCK_OWNER="$(ss -xlp 2>/dev/null | grep -- "/tmp/$VIKICAD_SOCKET" \
              | grep -o 'pid=[0-9]*' | head -1 | cut -d= -f2)"
if [[ -z "$MAINPID" || "$MAINPID" == "0" || "$MAINPID" != "$SOCK_OWNER" ]]; then
    echo "FAIL gui-ping: socket owned by '${SOCK_OWNER:-none}', unit MainPID '$MAINPID'"; exit 2
fi
echo "gui: PID $MAINPID, socket $VIKICAD_SOCKET"

for f in "$@"; do
    name="$(basename "$f")"
    [[ -f "$f" ]] || { echo "FAIL $name: absent"; fail=1; continue; }
    start=$SECONDS
    reply="$(rpc open "$f")"
    took=$((SECONDS - start))
    # VIKICAD_DWG_GUI_RAW=1 dumps the window's whole reply: the proof log keeps
    # the raw JSON, not only the row built from it.
    [[ "${VIKICAD_DWG_GUI_RAW:-0}" == "1" ]] && echo "raw: $reply"
    if [[ -z "$reply" ]]; then
        echo "FAIL $name: no reply within ${OPEN_TIMEOUT}s"; fail=1; continue
    fi
    ok="$(jget "$reply" "d.get('ok')")"
    # The window answers a refused open with {ok:true, result:{error:…}}: the
    # error is a RESULT field, not a transport failure.
    refusal="$(jget "$reply" "(d.get('result') or {}).get('error')")"
    if [[ "$ok" != "True" || -n "$refusal" ]]; then
        msg="${refusal:-$(jget "$reply" "d['error']['message'][:160]")}"
        echo "REFUSED $name ($took s): $msg"
        fail=1
        continue
    fi
    imp="$(jget "$reply" "d['result'].get('import') or {}")"
    dispatch="$(jget "$imp" "d.get('dispatch')")"
    count="$(jget "$imp" "d.get('entityCount')")"
    version="$(jget "$imp" "d.get('dwgVersion')")"
    reader="$(jget "$imp" "d.get('reader')")"
    elapsed="$(jget "$imp" "d.get('elapsedMs')")"
    summary="$(jget "$imp" "d.get('message','')[:110]")"
    echo "PASS $name · dispatch=$dispatch · $version · reader=$reader · entities=$count · gui=${took}s · import=${elapsed}ms"
    echo "     $summary"
done

exit "$fail"
