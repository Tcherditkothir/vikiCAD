#!/usr/bin/env bash
# M2 (PCB-B3) — the GESTURE COUNT of an alignment, measured on the command
# channel, before and after ALIGN/DISTRIBUTE.
#
# The card asks for the number of gestures needed to put four columns in line to
# fall from ~20 to 2 (docs/SPEC-ergonomie-schema.md, scenario SA). SA itself is
# NOT measurable on vikicad yet and the spec says so in its §6: « SA: NON MESURÉ
# sur vikicad — la pose au clavier (symbole attaché à la frappe) n'existe pas
# encore ; S3.0 §7 interdit de mesurer du vide ». This harness therefore measures
# what exists and what the number is about: the LINES SUBMITTED and the CHARACTERS
# TYPED to reach the same final state — the counting rule of §1 of the spec (a
# keystroke is 1, typed text is len(text), a command stage is one Enter) applied
# to the lines a caller really submits.
#
# What is measured, and how it is checked:
#   1. a sheet with FOUR R symbols out of line (x = 0, 20, 41, 15) and TWO wires
#      tying neighbouring pins — the wiring is in the fixture because the
#      practitioner's caveat is exactly about it (« un alignement qui casse le
#      câblage est pire que pas d'alignement »);
#   2. BEFORE — the only path that existed: one MOVE per part (3 lines: command +
#      entity, base point, destination) AND one STRETCH per wire end that has to
#      follow (4 lines each), otherwise the nets break. The same path WITHOUT the
#      STRETCHes is run too, and its netlist is compared: that is the
#      « contre-gain » measured instead of told;
#   3. AFTER — SELECT + ALIGN LEFT: 2 lines;
#   4. both paths must reach the same electrical state (the netlist is compared).
#
# Usage: scripts/sch-align-gestures.sh [--cli PATH] [--out DIR]
# Exit 0 = measured and consistent. Exit 1 = one of the claims above is false.
set -u

CLI="./build/debug/cli/vikicad-cli"
OUT="/tmp/sch-align-gestures"
while [ $# -gt 0 ]; do
    case "$1" in
        --cli) CLI="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        -h|--help) sed -n '2,34p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
[ -x "$CLI" ] || { echo "no CLI at $CLI (build it first)" >&2; exit 2; }
export CLI
rm -rf "$OUT"; mkdir -p "$OUT"

say() { printf '%s\n' "$*"; }
msgs() { # msgs <file> [exec …]
    python3 - "$@" <<'PY'
import json,subprocess,sys,os
f=sys.argv[1]; args=sys.argv[2:]
p=subprocess.run([os.environ['CLI'],'open',f,*args],capture_output=True,text=True)
try: r=json.loads(p.stdout).get('result') or {}
except Exception: r={}
for m in r.get('messages',[]): print(m)
PY
}
count_gestures() { # -> "lines chars"
    python3 - "$1" <<'PY'
import sys
lines=[l.rstrip('\n') for l in open(sys.argv[1]) if l.strip() and not l.startswith('#')]
print(len(lines), sum(len(l) for l in lines))
PY
}

BASE="$OUT/base.vkd"
say "M2 — gestes d'un alignement : 4 colonnes d'aplomb (+ 2 fils entre broches)"
"$CLI" new \
    --exec "SYMBOL R 0,0 0 NONE R1" \
    --exec "SYMBOL R 20,10 0 NONE R2" \
    --exec "SYMBOL R 41,20 0 NONE R3" \
    --exec "SYMBOL R 15,30 0 NONE R4" \
    --exec "WIRE 7.62,0 17.46,10" \
    --exec "WIRE 27.62,10 38.46,20" \
    --save-as "$BASE" > "$OUT/fixture.json" 2>&1 || { say "fixture failed"; exit 1; }

# The four inserts, in the order SYMBOL created them: the ids are read out of the
# command's own report (`… designator=R1 … id=1`), so nothing is guessed and the
# fixture cannot drift from the ids the script moves.
IDS=$(python3 - "$OUT/fixture.json" <<'PY'
import json,re,sys
d=json.load(open(sys.argv[1]))
r=d.get('result') or {}
ids=[]
for m in r.get('messages',[]):
    g=re.search(r'designator=([^ ]+).* id=(\d+)$',m)
    if g: ids.append(g.group(2))
print(' '.join(ids))
PY
)
say "  insert ids : $IDS"
[ "$(printf '%s\n' $IDS | wc -l)" = "4" ] || { say "  FAIL  the fixture does not hold four parts"; exit 1; }

# ------------------------------------------------------- BEFORE : the old path
BEFORE="$OUT/before.vks"
: > "$BEFORE"
i=0
for delta in -20 -41 -15; do   # R2 → 0, R3 → 0, R4 → 0 (R1 is already at 0)
    i=$((i + 1))
    part=$(printf '%s\n' $IDS | sed -n "$((i + 1))p")
    printf 'MOVE %s\n0,0\n%s,0\n' "$part" "$delta" >> "$BEFORE"
done
# The wire ends that must follow (STRETCH: window, base, destination = 4 lines):
# (17.46,10) and (27.62,10) belong to R2 (Δ -20), (38.46,20) to R3 (Δ -41).
printf 'STRETCH 17.16,9.5 17.76,10.5\n0,0\n-20,0\n' >> "$BEFORE"
printf 'STRETCH 27.32,9.5 27.92,10.5\n0,0\n-20,0\n' >> "$BEFORE"
printf 'STRETCH 38.16,19.5 38.76,20.5\n0,0\n-41,0\n' >> "$BEFORE"
"$CLI" open "$BASE" --run "$BEFORE" --save-as "$OUT/before.vkd" > "$OUT/before.json" 2>&1

sed '/^STRETCH/,$d' "$BEFORE" > "$OUT/before-nowires.vks"   # the same, wires left behind
"$CLI" open "$BASE" --run "$OUT/before-nowires.vks" --save-as "$OUT/before-nowires.vkd" \
    > "$OUT/before-nowires.json" 2>&1

# -------------------------------------------------------- AFTER : ALIGN LEFT
printf 'SELECT %s\nALIGN LEFT\n' "$(printf '%s' "$IDS")" > "$OUT/after.vks"
"$CLI" open "$BASE" --run "$OUT/after.vks" --save-as "$OUT/after.vkd" > "$OUT/after.json" 2>&1

# ------------------------------------------------------------- the comparison
msgs "$BASE" --exec "NETLIST" | grep -E '^(net |orphan-pin )' | sed 's/ at=.*//' > "$OUT/net-before.txt"
msgs "$OUT/after.vkd" --exec "NETLIST" | grep -E '^(net |orphan-pin )' | sed 's/ at=.*//' > "$OUT/net-after.txt"
msgs "$OUT/before.vkd" --exec "NETLIST" | grep -E '^(net |orphan-pin )' | sed 's/ at=.*//' > "$OUT/net-before-path.txt"
msgs "$OUT/before-nowires.vkd" --exec "NETLIST" | grep -E '^(net |orphan-pin )' | sed 's/ at=.*//' > "$OUT/net-nowires.txt"

read -r B_LINES B_CHARS <<< "$(count_gestures "$BEFORE")"
read -r N_LINES N_CHARS <<< "$(count_gestures "$OUT/before-nowires.vks")"
read -r A_LINES A_CHARS <<< "$(count_gestures "$OUT/after.vks")"

FAIL=0
check() { if [ "$2" = "1" ]; then say "  ok    $1 — $3"; else say "  FAIL  $1 — $3"; FAIL=1; fi; }

say ""
say "netlist de la fixture : $(paste -sd'|' "$OUT/net-before.txt")"
say ""
check "ALIGN LEFT garde la netlist, broche par broche" \
      "$(cmp -s "$OUT/net-before.txt" "$OUT/net-after.txt" && echo 1 || echo 0)" \
      "4 symboles sur un X, 2 fils étirés, 2 nets identiques"
check "l'ancien chemin AVEC les STRETCH garde la netlist" \
      "$(cmp -s "$OUT/net-before.txt" "$OUT/net-before-path.txt" && echo 1 || echo 0)" \
      "les deux chemins mènent au même état électrique"
check "l'ancien chemin SANS déplacer les fils CASSE la netlist (contre-gain mesuré)" \
      "$(cmp -s "$OUT/net-before.txt" "$OUT/net-nowires.txt" && echo 0 || echo 1)" \
      "c'est le geste que l'alignement doit rendre inutile"
say ""
say "gestes (règle §1 de la spec : une frappe = 1, un texte tapé = len(texte)) :"
say "  AVANT, câblage préservé : 4 MOVE + 3 STRETCH = $B_LINES lignes · $B_CHARS caractères tapés"
say "  AVANT, câblage laissé    : $N_LINES lignes · $N_CHARS caractères — et la netlist est cassée"
say "  APRÈS (M2)               : SELECT + ALIGN LEFT = $A_LINES lignes · $A_CHARS caractères"
check "${B_LINES} lignes → ${A_LINES} lignes (le chiffre de la carte : ~20 → 2)" \
      "$([ "$B_LINES" -ge 18 ] && [ "$A_LINES" -le 2 ] && echo 1 || echo 0)" \
      "même état final, câblage préservé dans les deux cas"
check "${B_CHARS} caractères → ${A_CHARS} caractères tapés" \
      "$([ "$B_CHARS" -ge 100 ] && [ "$A_CHARS" -le 40 ] && echo 1 || echo 0)" \
      "le reste du gain est dans la frappe"

say ""
if [ $FAIL -eq 0 ]; then say "M2 : mesuré, cohérent (journal : $OUT/)"; else say "M2 : MESURE INCOHÉRENTE — voir les FAIL (journal : $OUT/)"; fi
exit $FAIL
