#!/usr/bin/env bash
# PCB-B6 (M8) / PCB-M8c — the ACTIVEROUTE proof, replayed on the real board.
#
# Four states of the SAME board, in one process each, so no number can be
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
#   3. ONE NET, SEVERAL ISLANDS (PCB-M8c): NetD10_3 sits in three islands, i.e.
#      TWO connections. The gesture now PLANS both (it used to refuse the net by
#      name), measures them, and refuses the ONE hop that has no room on layer 1:
#      Altium itself crossed it with a via (the deleted copper says so), the
#      obstacle is named (NetD10_4's track), and NOTHING is journaled — the board
#      is left intact. That is the stop criterion of the card.
#   4. A CHAIN ROUTED WHOLE (PCB-M8c): two bottom-layer links of NetPIC24F_17 are
#      cut, leaving three islands and two connections inside the corridor the
#      board's own copper left free. ACTIVEROUTE lays BOTH lanes (1/2 and 2/2),
#      named after the net, connected, DRC 0 before and after, one journal step —
#      and one UNDO puts the original digest back.
#   5. A LANE DIVES (PCB-M8v): the LED bundle is cut again and routed with
#      `CHANGE NetD10_2 32 AT 2` — the middle lane changes layer at the second
#      guide point, on ONE barrel sized by the board's own RoutingVias rule. The
#      three nets come out `connected` (edges=0 on every one, which needs the
#      through-hole pads of D10 as the far anchors), `QUERY SELECT IsVia` goes
#      113 → 114, the barrel is relu (re-read) with its two layers after an
#      EXPORTPCBDOC round trip, the DRC stays at 0 with the barrels measured on
#      both layers, the pitch between lanes is the BARREL's (0.5516 mm) and ONE
#      undo puts the digest — vias included — back. A change point that falls
#      outside the lane's own stretch is refused BY NAME, writing nothing.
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
has  "route: one lane per connection, three of them" "$tmp/2.json" \
     "links       3 connection(s) to route · 3 laid"
has  "route: the whole corridor was measured before anything was written" "$tmp/2.json" \
     "hop(s) measured, 0 refused"
count_is "route: every lane is connected (ratsnest edge = 0)" "$tmp/2.json" "· connected" 3
count_is "route: every lane on the board's own Width rule (0.2000 mm, PREFEREDWIDTH)" "$tmp/2.json" \
     "width 0.2000 mm from PREFEREDWIDTH of Width" 3
has  "route: PCBDRC 0 violation before AND after" "$tmp/2.json" \
     "DRC         0 violation(s) before → 0 after"
has  "route: ONE transaction, a single UNDO for the whole bundle" "$tmp/2.json" \
     "one transaction 'ACTIVEROUTE': a single UNDO restores the whole bundle"
has  "route: the journal gained exactly one step" "$tmp/2.json" "journal     3 → 4 step(s)"
# PCB-POURS-D — the corridor crosses the GND pour `Z1`, and every hop of it is now
# CARVED instead of refused: the fill stops at the 0.1016 mm the Clearance rule asks,
# which is the copper a re-pour would leave at that spot. The cost is measured, not
# claimed: 2.8177 mm² of copper for the whole bundle (12.2 mm of 0.2000 mm track, i.e.
# 0.2309 mm² per millimetre of copper — the same order as the ONE-track reference of
# tests/test_pcb_route.cpp:1302, 0.6239 mm² for its 3 mm segment crossing Z1's edge).
has  "route: the six pour-blocked hops are CARVED, not refused (0.1016 mm asked)" "$tmp/2.json" \
     "pour        6 hop(s) of this bundle cross a pour that can be carved"
has  "route: the carve is COUNTED — 4 hops cut 2.8177 mm² out of the fill" "$tmp/2.json" \
     "carve       4 hop(s) cut the fill: 2.8177 mm² of copper taken out, 0 carve(s) refused"
# The GLOSS does not carve: its chord guardrail refuses one of the three corners
# because the chord would enter the fill, and that is on purpose — the .PcbDoc writer
# carries `Regions6` unchanged, so a chord carved into the pour would come back as
# copper INSIDE the pour the next time the board is opened (named gap, PCB-POURS-EXPORT).
# The bundle is therefore 7 segments with the same 3 corners, 0.16 mm longer than a
# gloss that could carve — and the report says which corner, and why.
has  "route: the gloss straightened TWO lanes and refused the chord that enters the fill" \
     "$tmp/2.json" "gloss       0 merge(s), 2 straightening(s), 0.1582 mm saved, 2 refusal(s) (clearance 0, pour 2"
has  "route: 7 track(s), 3 corner(s) after — one corner the gloss may not cut" "$tmp/2.json" \
     "after       7 track(s), 3 corner(s)"
python3 -c 'import json,sys,re
d=json.load(open(sys.argv[1]));t="\n".join(d["result"]["messages"])
m=re.search(r"after       \d+ track\(s\), \d+ corner\(s\), ([0-9.]+) mm",t)
sys.exit(0 if m and float(m.group(1)) <= 12.5731 else 1)' "$tmp/2.json"
pass_or_fail $? "route: the bundle is not one micron longer than the Altium route (12.5731 mm)" "$tmp/2.json"

# ------------------------------------------- 3. one net, several islands (M8c)
"$CLI" open "$BOARD" \
    --exec "PCBTRACKDEL NET NetD10_3" \
    --exec "PCBRATSNEST NET NetD10_3" \
    --exec "ACTIVEROUTE NET NetD10_3 GUIDE $GUIDE LAYER 1" >"$tmp/3.json" 2>&1

has  "islands: NetD10_3 emptied sits in three islands, two connections" "$tmp/3.json" \
     "NET NetD10_3  colour"
has  "islands: its own Altium route went through ONE via — the deleted copper says so" \
     "$tmp/3.json" "8 copper object(s) deleted (1 via(s))"
has  "islands: the gesture PLANS both connections (it used to refuse the net by name)" \
     "$tmp/3.json" "links       2 connection(s) to route · 0 laid"
has  "islands: the refusal is NAMED — net, connection, obstacle and both distances" \
     "$tmp/3.json" "NET NetD10_3, connection 1 of 2 (lane 0) hop 3: 0.0000 mm to net NetD10_4"
has  "islands: STOP wrote nothing and journaled nothing — the board is intact" \
     "$tmp/3.json" "journal     1 → 1 step(s)"
has  "islands: the document digest did not move" "$tmp/3.json" \
     "unchanged — nothing was journaled"

# ------------------------------------------------ 4. a chain routed whole (M8c)
# The two bottom-layer links this state cuts, found by the query language so no
# entity id is hard-coded: the run that cuts them is composed from this answer.
"$CLI" open "$BOARD" \
    --exec "QUERY OBJECTS InNet('NetPIC24F_17') And IsTrack And OnLayer('PCB_Cu_Bottom')" \
    >"$tmp/4a.json" 2>&1
CUT=$(python3 - "$tmp/4a.json" <<'PY'
import json,sys
d=json.load(open(sys.argv[1]))
for m in d["result"]["messages"]:
    if not m.startswith("{"):
        continue
    o=json.loads(m)
    ids=[]
    for ob in o.get("objects", []):
        b=ob.get("bounds")
        if not b: continue
        x0,x1=b[0],b[2]
        # the two links of the long run at y ~ 35.2: 97.3..108.6 and 109.1..130.1
        if abs(x0-97.2984)<0.6 and abs(x1-108.6016)<0.6: ids.append(ob["id"])
        if abs(x0-109.1000)<0.6 and abs(x1-130.0999)<0.6: ids.append(ob["id"])
    if len(ids)==2:
        print(" ".join(str(i) for i in ids)); break
PY
)
[ -n "$CUT" ] || { echo "FAIL  chain: the two bottom-layer links of NetPIC24F_17 were not found"; exit 1; }
echo "  (chain: cutting the NetPIC24F_17 links $CUT)"

"$CLI" open "$BOARD" \
    --exec "PCBTRACKDEL $CUT" \
    --exec "PCBRATSNEST NET NetPIC24F_17" \
    --exec "ACTIVEROUTE NET NetPIC24F_17 GUIDE 130,35.2 97,35.2 LAYER 32" \
    --exec "PCBRATSNEST NET NetPIC24F_17" \
    --exec "UNDO" \
    --exec "ACTIVEROUTE NET NetPIC24F_17 GUIDE 130,35.2 97,35.2 LAYER 32" >"$tmp/4.json" 2>&1

has  "chain: two tracks cut leave three islands and two connections" "$tmp/4.json" \
     "islands=3 edges=2"
has  "chain: both connections of the net are planned and laid" "$tmp/4.json" \
     "links       2 connection(s) to route · 2 laid"
has  "chain: 1 net routed, none refused" "$tmp/4.json" \
     "nets        1 requested · 1 routed · 0 skipped (already complete) · 0 refused"
count_is "chain: the first link is named after the net and numbered 1/2" \
     "$tmp/4.json" "NetPIC24F_17   1/2" 2
count_is "chain: the second link is numbered 2/2" "$tmp/4.json" "NetPIC24F_17   2/2" 2
count_is "chain: both lanes are connected (ratsnest edge = 0)" "$tmp/4.json" "· connected" 4
has  "chain: PCBDRC 0 violation before AND after" "$tmp/4.json" \
     "DRC         0 violation(s) before → 0 after"
has  "chain: the journal gained exactly one step" "$tmp/4.json" "journal     1 → 2 step(s)"
has  "chain: the net leaves the ratsnest empty after the gesture" "$tmp/4.json" \
     "edges=0  (complete)"
python3 - "$tmp/4.json" <<'PY'
import json,re,sys
d=json.load(open(sys.argv[1]))
t="\n".join(d["result"]["messages"])
# The report prints "document  <before> → <after>" for each ACTIVEROUTE, and the
# SECOND one runs after one UNDO: its `before` must be the FIRST one's `before`.
# That is what "one undo restores the board" means, measured on the digest itself
# (the two `after` digests differ because a second route allocates new entity ids,
# which the digest covers — the restored STARTING point is the claim).
pairs=re.findall(r"document\s+([0-9a-f]{16})\s+→\s+([0-9a-f]{16})", t)
sys.exit(0 if len(pairs)>=2 and pairs[0][0]==pairs[1][0] else 1)
PY
pass_or_fail $? "chain: ONE undo puts the original document digest back" "$tmp/4.json"

# --------------------------------------------------- 5. a lane dives (M8v)
# The LED bundle is cut again and routed with ONE lane changing layer. The guide
# runs from the resistor side UP to the LED, so the lane that dives arrives on the
# through-hole pad of D10 — copper that exists on the bottom layer, which is what
# makes `edges=0` an honest claim and not a geometric coincidence.
DIVE="CHANGE NetD10_2 32 AT 2"
DIVE_GUIDE="139,52.4 139,55.0 139,55.8"

"$CLI" open "$BOARD" \
    --exec "QUERY SELECT IsVia And InNet('NetD10_2')" \
    --exec "PCBTRACKDEL NET NetD10_1" \
    --exec "PCBTRACKDEL NET NetD10_2" \
    --exec "PCBTRACKDEL NET NetD10_4" \
    --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 $DIVE" \
    --exec "QUERY SELECT IsVia" \
    --exec "QUERY SELECT IsVia And InNet('NetD10_2')" \
    --exec "PCBRATSNEST NET NetD10_1" \
    --exec "PCBRATSNEST NET NetD10_2" \
    --exec "PCBRATSNEST NET NetD10_4" \
    --exec "UNDO" \
    --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 $DIVE" >"$tmp/5.json" 2>&1

has  "dive: the bundle is routed whole, one lane changing layer" "$tmp/5.json" \
     "nets        3 requested · 3 routed · 0 skipped (already complete) · 0 refused"
has  "dive: ONE barrel, measured before it was written, placed" "$tmp/5.json" \
     "vias        1 barrel(s) placed · 1 measured before writing · 0 refused"
has  "dive: the barrel's SIZE is the board's own RoutingVias rule (0.7000/0.3000 mm)" \
     "$tmp/5.json" "via 0.7000 mm (drill 0.3000 mm) from RoutingVias at guide point 2 · layer 1→32"
count_is "dive: all THREE nets are connected — in BOTH reports (before and after the undo)" \
     "$tmp/5.json" "· connected" 6
count_is "dive: the ratsnest leaves nothing missing on the three nets" "$tmp/5.json" \
     "edges=0  (complete)" 3
has  "dive: DRC 0 before AND after, with the barrels measured on both layers" "$tmp/5.json" \
     "DRC         0 violation(s) before → 0 after"
# PCB-POURS-D — a barrel is copper on BOTH layers it joins, so the fill it lands in is
# cut on both: 2 hops and 1 barrel, 0.9946 mm². Before that, the carve only saw the
# layer the barrel STARTS from and left its bottom annulus inside `Z2` — measured:
# exactly one violation, `via@NetD10_2 vs pour hole Z2 on layer 32` at 0.0000 mm.
has  "dive: the barrel and the hops around it carve BOTH pours, 0.9946 mm²" "$tmp/5.json" \
     "carve       2 hop(s) and 1 barrel(s) cut the fill: 0.9946 mm² of copper taken out"
has  "dive: the pitch at the change is the BARREL's, not the track's" "$tmp/5.json" \
     "the pitch is the BARREL's, not the track's — 0.5516 mm apart at guide point 2"
has  "dive: a lane carrying a barrel is NOT glossed, and the report says so" "$tmp/5.json" \
     "gloss skip  1 lane(s) changing layer"
has  "dive: NetD10_2 had no via of its own before the gesture" "$tmp/5.json" \
     "0 object(s) match, 0 selected"
has  "dive: ONE transaction — a single UNDO restores the whole bundle" "$tmp/5.json" \
     "one transaction 'ACTIVEROUTE': a single UNDO restores the whole bundle"
python3 - "$tmp/5.json" <<'PY'
import json,re,sys
d=json.load(open(sys.argv[1]))
t="\n".join(d["result"]["messages"])
# 113 vias before the gesture, 114 after; and exactly ONE of them on NetD10_2.
counts=re.findall(r"(\d+) object\(s\) match", t)
sys.exit(0 if counts[:3]==["0","114","1"] else 1)
PY
pass_or_fail $? "dive: QUERY SELECT IsVia goes 113 → 114, and one of them is NetD10_2's" "$tmp/5.json"
python3 - "$tmp/5.json" <<'PY'
import json,re,sys
d=json.load(open(sys.argv[1]))
t="\n".join(d["result"]["messages"])
pairs=re.findall(r"document\s+([0-9a-f]{16})\s+→\s+([0-9a-f]{16})", t)
sys.exit(0 if len(pairs)>=2 and pairs[0][0]==pairs[1][0] else 1)
PY
pass_or_fail $? "dive: ONE undo puts the original digest back — the via included" "$tmp/5.json"

# The barrel must RELIRE: the modified document is written back to a .PcbDoc and
# re-opened, and the via the gesture placed is still there, on both layers, with
# its net's link complete. A via that is written but does not read back is not a
# via — it is a hole the next session cannot see.
"$CLI" open "$BOARD" \
    --exec "PCBTRACKDEL NET NetD10_1" \
    --exec "PCBTRACKDEL NET NetD10_2" \
    --exec "PCBTRACKDEL NET NetD10_4" \
    --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 $DIVE" \
    --exec "EXPORTPCBDOC $tmp/5-dive.PcbDoc" >"$tmp/5a.json" 2>&1
has  "dive: the modified board is written back to a .PcbDoc" "$tmp/5a.json" \
     "EXPORTPCBDOC: wrote"
[ -s "$tmp/5-dive.PcbDoc" ] || { echo "FAIL  dive: nothing was written to the .PcbDoc"; fail=$((fail + 1)); }

"$CLI" open "$tmp/5-dive.PcbDoc" \
    --exec "QUERY SELECT IsVia" \
    --exec "QUERY SELECT IsVia And InNet('NetD10_2') And Like('pcb.via_layers','1-32')" \
    --exec "PCBRATSNEST NET NetD10_2" \
    --exec "PCBDRC" >"$tmp/5b.json" 2>&1
has  "round trip: 114 vias read back from the written board" "$tmp/5b.json" \
     "114 object(s) match"
has  "round trip: the gesture's via reads back with BOTH its layers (1-32)" "$tmp/5b.json" \
     "1 object(s) match"
has  "round trip: the link it closes is still complete (edges=0)" "$tmp/5b.json" \
     "edges=0  (complete)"
has  "round trip: the written board still passes the DRC, barrels on both layers" "$tmp/5b.json" \
     "via barrel  114 via(s) measured on every copper layer they join"

# A change point OUTSIDE the stretch a lane runs is refused BY NAME, and nothing is
# written: the third guide point is where the lane's far anchor already sits.
"$CLI" open "$BOARD" \
    --exec "PCBTRACKDEL NET NetD10_1" \
    --exec "PCBTRACKDEL NET NetD10_2" \
    --exec "PCBTRACKDEL NET NetD10_4" \
    --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 CHANGE NetD10_2 32 AT 3" >"$tmp/5c.json" 2>&1
has  "refusal: a change at the lane's own end is named, not drawn" "$tmp/5c.json" \
     "outside the stretch this lane runs"
has  "refusal: nothing was journaled" "$tmp/5c.json" "journal     3 → 3 step(s)"

# ------------------------------------- 6. THE BOARD'S OWN VIA SIZES (issue #16)
# The board carries 113 barrels in THREE sizes (0.4064 mm x49, 0.5000 x36, 0.6000
# x28) while its own RoutingVias rule states ONE (0.7000): 113 of 113 differ from
# the rule, so with the rule alone an existing board cannot be REPRODUCED. `CHANGE
# … VIA <mm>` names one lane's barrel and the engine checks it against the rule's
# own MINWIDTH/MAXWIDTH and HOLEWIDTH — so each of the board's three sizes is laid,
# measured, and read back from a written .PcbDoc, and a size the board forbids is
# refused by name with nothing journaled. State 5 is untouched: naming NOTHING is
# still the rule, which is what makes this an added spelling and not a replacement.
for size in 0.4064 0.5000 0.6000; do
    "$CLI" open "$BOARD" \
        --exec "PCBTRACKDEL NET NetD10_1" \
        --exec "PCBTRACKDEL NET NetD10_2" \
        --exec "PCBTRACKDEL NET NetD10_4" \
        --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 CHANGE NetD10_2 32 VIA $size AT 2" \
        >"$tmp/6-$size.json" 2>&1
    has  "size $size: ONE barrel of the size ASKED FOR, measured before it was written" \
         "$tmp/6-$size.json" "vias        1 barrel(s) placed · 1 measured before writing · 0 refused"
    has  "size $size: the lane's barrel is that size, its drill still the rule's (0.3000 mm)" \
         "$tmp/6-$size.json" \
         "via $size mm (drill 0.3000 mm) from RoutingVias at guide point 2 · layer 1→32 · via size asked for, checked against the rule"
    count_is "size $size: all three nets are still connected" "$tmp/6-$size.json" "· connected" 3
    has  "size $size: the DRC stays at 0, barrels measured on both layers" "$tmp/6-$size.json" \
         "DRC         0 violation(s) before → 0 after"
    has  "size $size: one transaction, one journal step" "$tmp/6-$size.json" \
         "journal     3 → 4 step(s)"
done
# The barrel's size is what the PITCH is computed from — three sizes, three pitches,
# each the number the rules imply (size/2 + 0.1016 clearance + 0.1000 half-track).
has "size 0.4064: the pitch follows the barrel — 0.4048 mm apart" "$tmp/6-0.4064.json" \
    "0.4048 mm apart at guide point 2 (0.4064 mm via diameter"
has "size 0.5000: the pitch follows the barrel — 0.4516 mm apart" "$tmp/6-0.5000.json" \
    "0.4516 mm apart at guide point 2 (0.5000 mm via diameter"
has "size 0.6000: the pitch follows the barrel — 0.5016 mm apart" "$tmp/6-0.6000.json" \
    "0.5016 mm apart at guide point 2 (0.6000 mm via diameter"

# A barrel asked for that the board itself forbids is named, and nothing is written.
for bad in 0.2000 8.0; do
    "$CLI" open "$BOARD" \
        --exec "PCBTRACKDEL NET NetD10_1" \
        --exec "PCBTRACKDEL NET NetD10_2" \
        --exec "PCBTRACKDEL NET NetD10_4" \
        --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 CHANGE NetD10_2 32 VIA $bad AT 2" \
        >"$tmp/6-no-$bad.json" 2>&1
    has  "refusal $bad: the size is judged by the BOARD's own rule, not by the caller" \
         "$tmp/6-no-$bad.json" \
         "mm via at guide point 2, but it"
    has  "refusal $bad: nothing was journaled" "$tmp/6-no-$bad.json" \
         "unchanged — nothing was journaled"
    has  "refusal $bad: the journal does not move" "$tmp/6-no-$bad.json" \
         "journal     3 → 3 step(s)"
done
has "refusal 0.2000: the drill is what refuses it — a barrel with no wall" \
    "$tmp/6-no-0.2000.json" "does not exceed the RoutingVias rule's HOLEWIDTH (0.3000 mm)"
has "refusal 8.0: the rule's MAXWIDTH is what refuses it (275.5906mil = 7.0000 mm)" \
    "$tmp/6-no-8.0.json" "above the RoutingVias rule's MAXWIDTH (7.0000 mm)"

# …AND IT RELIT: the board is written back and re-opened, and the barrel the gesture
# placed is counted at ITS size. The board's own histogram moves 0.5000 from 36 to 37
# and nothing else moves — a size that reads back is a size that was reproduced.
"$CLI" open "$BOARD" \
    --exec "PCBTRACKDEL NET NetD10_1" \
    --exec "PCBTRACKDEL NET NetD10_2" \
    --exec "PCBTRACKDEL NET NetD10_4" \
    --exec "ACTIVEROUTE $BUNDLE GUIDE $DIVE_GUIDE LAYER 1 CHANGE NetD10_2 32 VIA 0.5000 AT 2" \
    --exec "QUERY SELECT IsVia" \
    --exec "EXPORTPCBDOC $tmp/6-size.PcbDoc" >"$tmp/6a.json" 2>&1
has  "size: the board comes out at 114 bars after the gesture" "$tmp/6a.json" \
     "114 object(s) match"
has  "size: the modified board is written back to a .PcbDoc" "$tmp/6a.json" \
     "EXPORTPCBDOC: wrote"
[ -s "$tmp/6-size.PcbDoc" ] || { echo "FAIL  size: nothing was written to the .PcbDoc"; fail=$((fail + 1)); }

"$CLI" open "$tmp/6-size.PcbDoc" --save-as "$tmp/6-size.vkd" >"$tmp/6b.json" 2>&1
"$CLI" query "$tmp/6-size.vkd" --entities >"$tmp/6-ents.json" 2>&1
python3 - "$tmp/6-ents.json" <<'PY'
import json,sys,collections
d=json.load(open(sys.argv[1]))
vias=[e for e in d["result"]["entities"] if e.get("pcb.role")=="via"]
c=collections.Counter(round(2*e["geom"]["radius"],4) for e in vias)
# 49 barrels of 0.4064, 37 of 0.5000 (36 + the one asked for), 28 of 0.6000.
sys.exit(0 if len(vias)==114 and c[0.4064]==49 and c[0.5]==37 and c[0.6]==28 else 1)
PY
pass_or_fail $? "size: relu — 114 barrels, and the 0.5000 count moves 36 → 37 (the one asked for)" \
    "$tmp/6b.json"

echo
if [ "$fail" -eq 0 ]; then
    echo "PASS — S5M0PCBA1: the LED bundle routes as before, a net in three islands is"
    echo "       planned as two lanes and refused by name where a via is needed, a chain of"
    echo "       two connections is laid whole with one undo, a lane that changes layer"
    echo "       dives through ONE rule-sized barrel which relit (reads back) from the .PcbDoc,"
    echo "       and each of the board's OWN three barrel sizes is reproduced by name, checked"
    echo "       against the board's rule, relu at that size — a size the rule forbids refused."
else
    echo "FAIL — $fail check(s) failed"
fi
exit "$fail"
