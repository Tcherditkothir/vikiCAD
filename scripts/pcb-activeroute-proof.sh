#!/usr/bin/env bash
# PCB-B6 (M8) — the ACTIVEROUTE proof, replayed on the real board.
#
# Two states of the SAME board, in one process each, so no number can be
# confused with a previous run:
#
#   1. UNTOUCHED: the LED series-resistor bundle (NetD10_1, NetD10_2, NetD10_4 —
#      six pads, six tracks) as Altium routed it. ACTIVEROUTE is asked for it and
#      reports the bundle's own copper (`before 6 track(s), 3 corner(s), 12.5731
#      mm`) before skipping every net as already complete. That `before` line is
#      the "avant" of the card, measured by the same instrument as the "après".
#   2. BUNDLE REMOVED: PCBTRACKDEL empties the three nets, the ratsnest shows one
#      missing connection per net, and ACTIVEROUTE lays the three lanes along a
#      guide. The output must say 3 routed, 0 DRC violation before AND after,
#      every lane `connected`, and one UNDO for the whole bundle.
#
# The exit code is the number of checks that failed; a green run prints PASS.
set -u

CLI=${CLI:-./build/debug/cli/vikicad-cli}
REF=${REF:-$HOME/computer/pcbdoc-ref}
BOARD=$REF/S5M0PCBA1.PcbDoc
[ -x "$CLI" ] || { echo "no CLI at $CLI — build debug first"; exit 2; }
[ -f "$BOARD" ] || { echo "no board at $BOARD"; exit 2; }
command -v python3 >/dev/null || { echo "python3 is needed to read the CLI's JSON"; exit 2; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
BUNDLE="NET NetD10_1 NET NetD10_2 NET NetD10_4"
GUIDE="139,55.8 139,52.5"

fail=0
# The CLI answers one JSON object; `messages` is the human report.
report() { python3 -c 'import json,sys;d=json.load(open(sys.argv[1]));print("\n".join(d["result"]["messages"]))' "$1"; }

pass_or_fail() { # pass_or_fail <0|1> <label> <file>
    if [ "$1" -eq 0 ]; then
        echo "PASS  $2"
    else
        echo "FAIL  $2"
        report "$3" | tail -n 14
        fail=$((fail + 1))
    fi
}

has() { # has <label> <file> <fixed string>
    python3 -c 'import json,sys
d=json.load(open(sys.argv[1]));t="\n".join(d["result"]["messages"])
sys.exit(0 if sys.argv[2] in t else 1)' "$2" "$3"
    pass_or_fail $? "$1" "$2"
}

count_is() { # count_is <label> <file> <fixed string> <n>
    python3 -c 'import json,sys
d=json.load(open(sys.argv[1]));t="\n".join(d["result"]["messages"])
sys.exit(0 if t.count(sys.argv[2])==int(sys.argv[3]) else 1)' "$2" "$3" "$4"
    pass_or_fail $? "$1" "$2"
}

echo "== board: $BOARD"

# ---------------------------------------------------------------- 1. untouched
"$CLI" open "$BOARD" --exec "ACTIVEROUTE $BUNDLE GUIDE $GUIDE LAYER 1" >"$tmp/1.json" 2>&1
has  "untouched: the bundle is already routed, every net is skipped" "$tmp/1.json" \
     "0 routed · 3 skipped (already complete) · 0 refused"
has  "untouched: the Altium route is 6 track(s), 3 corner(s), 12.5731 mm" "$tmp/1.json" \
     "before      6 track(s), 3 corner(s), 12.5731 mm"
has  "untouched: nothing was journaled" "$tmp/1.json" "unchanged — nothing was journaled"

# -------------------------------------------------------------- 2. bundle out
"$CLI" open "$BOARD" \
    --exec "PCBTRACKDEL NET NetD10_1" \
    --exec "PCBTRACKDEL NET NetD10_2" \
    --exec "PCBTRACKDEL NET NetD10_4" \
    --exec "PCBRATSNEST" \
    --exec "ACTIVEROUTE $BUNDLE GUIDE $GUIDE LAYER 1" >"$tmp/2.json" 2>&1

has  "bundle out: every net of the bundle misses exactly one connection" "$tmp/2.json" \
     "NET NetD10_1  colour"
count_is "bundle out: three nets are incomplete, one edge each" "$tmp/2.json" \
     "edges=1" 3
has  "route: 3 nets routed, none refused" "$tmp/2.json" \
     "nets        3 requested · 3 routed · 0 skipped (already complete) · 0 refused"
has  "route: the whole corridor was measured before anything was written" "$tmp/2.json" \
     "hop(s) measured, 0 refused"
count_is "route: every lane is connected (ratsnest edge = 0)" "$tmp/2.json" "· connected" 3
count_is "route: every lane on the board's own Width rule (0.2000 mm, PREFEREDWIDTH)" "$tmp/2.json" \
     "width 0.2000 mm from PREFEREDWIDTH of Width" 3
has  "route: PCBDRC 0 violation before AND after" "$tmp/2.json" \
     "DRC         0 violation(s) before → 0 after"
has  "route: ONE transaction, a single UNDO for the whole bundle" "$tmp/2.json" \
     "one transaction 'ACTIVEROUTE': a single UNDO restores the whole bundle"
has  "route: the journal gained exactly one step" "$tmp/2.json" "journal     4 → 5 step(s)"
has  "route: 6 track(s), 3 corner(s) after — the same shape as Altium's" "$tmp/2.json" \
     "after       6 track(s), 3 corner(s)"
has  "route: the gloss straightened the lanes and refused nothing" "$tmp/2.json" \
     "gloss       0 merge(s), 3 straightening(s)"
python3 -c 'import json,sys,re
d=json.load(open(sys.argv[1]));t="\n".join(d["result"]["messages"])
m=re.search(r"after       \d+ track\(s\), \d+ corner\(s\), ([0-9.]+) mm",t)
sys.exit(0 if m and float(m.group(1)) <= 12.5731 else 1)' "$tmp/2.json"
pass_or_fail $? "route: the bundle is not one micron longer than the Altium route (12.5731 mm)" "$tmp/2.json"

echo
if [ "$fail" -eq 0 ]; then
    echo "PASS — S5M0PCBA1: the LED bundle is routed, joined, on its rule width, DRC 0/0, one undo."
else
    echo "FAIL — $fail check(s) failed"
fi
exit "$fail"
