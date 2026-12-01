#!/usr/bin/env bash
# pcb-ux2-drag-stretch.sh — PCB-UX2 : glisser une EXTRÉMITÉ de piste étire le cuivre
# attaché, dans la vraie fenêtre, avec de VRAIS mouvements de souris X11.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-ux2-drag-stretch.sh [--target release|debug] [--out DIR]
#
# Ce que le harnais prouve, chaque ligne avec son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ (on ne pilote jamais la fenêtre de
#      Lex) et S5M0PCBA1 s'ouvre : ratsnest 0 arête, PCBDRC 0 violation ;
#   2. le board est cadré jusqu'à ce que 8 px de souris valent ~0,2 mm, et `PCBDRAG
#      PICK` dit que la presse saisit bien une EXTRÉMITÉ (pas un segment, pas une
#      pièce) — le geste est armé sur la règle, pas sur une supposition ;
#   3. PENDANT le geste, `query ui` publie `drag.kind = endpoint`, l'aperçu
#      (`entities`, `followed`) : le voisin du MÊME net suit la main ;
#   4. au relâchement, `lastDrag` dit `entities=2`, `followed=1`, `transactions=1`,
#      `join{ran, islandsBefore=1, islandsAfter=1, refused=false}` et
#      `drc{before=0, after=0} : l'étirement a été ÉCRIT, le net est resté d'un seul
#      tenant, et aucune règle n'a été violée ;
#   5. `PCBRATSNEST NET <net>` redit 0 arête après le geste : le cuivre est joint ;
#   6. un `UNDO` ramène le digest géométrique du document à sa valeur d'origine
#      (un geste = un Ctrl+Z) ;
#   7. un glisser de SEGMENT dont une extrémité tombe sur une pastille est REFUSÉ
#      NOMMÉ (objet + coordonnées + la règle), `lastDrag.refused = true`,
#      `transactions = 0`, et le digest n'a pas bougé : jamais un demi-geste.
#
# Dépendances : bash, python3, xdotool, systemd --user, Xvfb (ou un DISPLAY).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=release
OUT=""
while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        -h|--help) sed -n '2,32p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

BOARD="$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc"
CLI="$ROOT/build/$TARGET/cli/vikicad-cli"
GUI="$ROOT/build/$TARGET/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
[ -f "$BOARD" ] || { echo "absent : $BOARD" >&2; exit 3; }
command -v xdotool >/dev/null || { echo "xdotool requis" >&2; exit 3; }
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/pcb-ux2-stretch-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé + unité systemd par exécution (LESSONS 2026-11-30).
export VIKICAD_SOCKET="vikicad-ux2-$$"
UNIT="vikicad-ux2-$$"
FAILS=0
ROWS=()

cleanup() {
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    rm -f "/tmp/$VIKICAD_SOCKET"
}
trap cleanup EXIT INT TERM

record() { ROWS+=("$1|$2|$3"); [ "$1" = FAIL ] && FAILS=$((FAILS + 1)); return 0; }
assert_eq() { if [ "$2" = "$3" ]; then record PASS "$1" "= $2"; else record FAIL "$1" "attendu '$3', obtenu '$2'"; fi; }
assert_ne() { if [ "$2" != "$3" ]; then record PASS "$1" "$2"; else record FAIL "$1" "identique à '$3'"; fi; }
assert_ge() { if python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) >= float(sys.argv[2]) else 1)" "$2" "$3"; then
        record PASS "$1" "$2 >= $3"; else record FAIL "$1" "attendu >= $3, obtenu $2"; fi; }
assert_in() { case "$2" in *"$3"*) record PASS "$1" "contient « $3 »" ;; *) record FAIL "$1" "« $3 » absent de : $2" ;; esac; }

print_table() {
    echo
    printf '%-4s | %-56s | %s\n' RES ETAPE DETAIL
    printf -- '-----+----------------------------------------------------------+---------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-56s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb-ux2-drag-stretch: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-ux2-drag-stretch: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
}
die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }
ui_get() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; print($2)" 2>/dev/null; }
msgs() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print('\n'.join(d['result'].get('messages',[])))" 2>/dev/null; }
w2s() { # $1 = view json, $2 x, $3 y -> "px py"
    printf '%s' "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["view"]
c=d["canvas"]; cx=c["x"]+c["w"]/2.0; cy=c["y"]+c["h"]/2.0
print(int(round(cx+(float(sys.argv[1])-d["center"]["x"])*d["pixels_per_mm"])),
      int(round(cy-(float(sys.argv[2])-d["center"]["y"])*d["pixels_per_mm"])))
' "$2" "$3"
}
scale_of() { printf '%s' "$1" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))" 2>/dev/null; }
digest_now() { jget "$(rpc query digest)" "d['result']['digest']"; }
in_canvas() { # $1 px $2 py -> 0 when the point is inside the canvas rect
    local view c
    view="$(rpc query view)"
    c="$(printf '%s' "$view" | python3 -c "
import json,sys
v=json.load(sys.stdin)['result']['view']['canvas']
print(int(v['x']+8), int(v['y']+8), int(v['x']+v['w']-8), int(v['y']+v['h']-8))")"
    local x0 y0 x1 y1
    read -r x0 y0 x1 y1 <<<"$c"
    [ "$1" -ge "$x0" ] && [ "$1" -le "$x1" ] && [ "$2" -ge "$y0" ] && [ "$2" -le "$y1" ]
}
shot() {
    local name="$1" path="$2"
    local out ok
    out="$(rpc screenshot "$path")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else record FAIL "$name" "capture échouée : $out"; fi
}

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------
echo "pcb-ux2-drag-stretch: lancement de la fenêtre ($TARGET)..."
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=DISPLAY="$DISPLAY" \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die gui-start "systemd-run a échoué"

up=""
for _ in $(seq 1 50); do
    [ "$(jget "$(rpc ping)" "d['result'].get('pong')")" = "True" ] && { up=1; break; }
    sleep 0.2
done
[ -n "$up" ] || die gui-ping "la fenêtre ne répond pas au ping en 10 s"
MAINPID="$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)"
WID="$(xdotool search --pid "$MAINPID" 2>/dev/null | head -1)"
[ -n "$WID" ] || die gui-window "aucune fenêtre X pour le PID $MAINPID"
record PASS gui-ping "socket privé $VIKICAD_SOCKET, PID $MAINPID, fenêtre $WID"

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"

# ---- (2) l'état de départ : board routé, DRC à zéro, digest -----------------
D0="$(digest_now)"
record PASS "digest de départ" "$D0"
BEFORE="$(msgs "$(rpc exec "PCBRATSNEST")")"
LINE="$(printf '%s\n' "$BEFORE" | grep -E '^[0-9]+ net\(s\)' | head -1)"
echo "$LINE" | grep -q ' 0 edge(s)' && record PASS "board routé : 0 arête" "$LINE" \
                                    || record FAIL "board routé" "$LINE"
DRC0="$(msgs "$(rpc exec "PCBDRC")" | grep -E 'violation' | head -1)"
assert_in "PCBDRC avant le geste" "$DRC0" "0 violation"

# ---- (3) la cible : une EXTRÉMITÉ de piste que la presse saisit vraiment ----
# (134.1, 30.1) : le noeud d'un coude de +3V3_reg sur la couche 1. Mesuré au
# préalable : 2 entités bougent, 1 voisin suit, le net reste d'un seul tenant et
# le DRC reste à 0 — un glissement de 0,2 mm LE LONG de la piste.
NET="+3V3_reg"
NX=134.1
NY=30.1
PICK="$(msgs "$(rpc exec "PCBDRAG PICK $NX,$NY")" | grep 'PCBDRAG PICK' | head -1)"
assert_in "la presse saisit une extrémité" "$PICK" "endpoint $NET"

# Cadrage : il faut que 8 px valent ~0,2 mm, donc >= 40 px/mm. Le zoom suit la
# souris, donc on la repose sur le noeud à chaque cran.
rpc exec "GRIDSNAP OFF" >/dev/null
view="$(rpc query view)"
px=($(w2s "$view" "$NX" "$NY"))
xdotool mousemove "${px[0]}" "${px[1]}"
SCALE="$(scale_of "$view")"
for _ in $(seq 1 30); do
    python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) >= 40.0 else 1)" "$SCALE" && break
    xdotool click 4
    sleep 0.15
    view="$(rpc query view)"
    SCALE="$(scale_of "$view")"
    px=($(w2s "$view" "$NX" "$NY"))
    xdotool mousemove "${px[0]}" "${px[1]}"
done
assert_ge "cadrage (8 px ≈ 0,2 mm)" "$SCALE" "40"
record PASS "pixels du noeud" "(${px[0]}, ${px[1]}) à $SCALE px/mm"
shot "capture AVANT le geste" "$OUT/ux2-1-avant.png"

# ---- (4) LE GESTE : presser l'extrémité, tirer, relâcher --------------------
STEP="$(python3 -c "print(max(5, int(round(0.2*$SCALE))))")"
px=($(w2s "$(rpc query view)" "$NX" "$NY"))
xdotool mousemove "${px[0]}" "${px[1]}"
sleep 0.3
xdotool mousedown 1
sleep 0.15
xdotool mousemove $((px[0] + STEP / 2)) $((px[1] - STEP / 2))
sleep 0.1
xdotool mousemove "${px[0]}" $((px[1] - STEP))
sleep 0.3

ui="$(rpc query ui)"
DK="$(ui_get "$ui" "d['drag']['kind']")"
DA="$(ui_get "$ui" "d['drag']['active']")"
PE="$(ui_get "$ui" "d['drag']['preview']['entities']")"
PF="$(ui_get "$ui" "d['drag']['preview']['followed']")"
DM="$(ui_get "$ui" "d['drag']['deltaMm']")"
record PASS "PENDANT le geste, la géométrie demandée" "delta $DM mm"
assert_eq "PENDANT le geste, le geste armé est une EXTRÉMITÉ" "$DK" "endpoint"
assert_eq "PENDANT le geste, le glisser est actif" "$DA" "True"
assert_eq "PENDANT le geste, l'aperçu porte la piste ET son voisin" "$PE" "2"
assert_eq "PENDANT le geste, UN voisin du même net suit" "$PF" "1"
shot "capture PENDANT le geste" "$OUT/ux2-2-pendant.png"

xdotool mouseup 1
sleep 0.5
ui="$(rpc query ui)"
LK="$(ui_get "$ui" "d['lastDrag']['kind']")"
LE="$(ui_get "$ui" "d['lastDrag']['entities']")"
LF="$(ui_get "$ui" "d['lastDrag']['followed']")"
LT="$(ui_get "$ui" "d['lastDrag']['transactions']")"
JR="$(ui_get "$ui" "d['lastDrag']['join']['ran']")"
JB="$(ui_get "$ui" "d['lastDrag']['join']['islandsBefore']")"
JA="$(ui_get "$ui" "d['lastDrag']['join']['islandsAfter']")"
JX="$(ui_get "$ui" "d['lastDrag']['join']['refused']")"
DB="$(ui_get "$ui" "d['lastDrag']['drc']['before']")"
DF="$(ui_get "$ui" "d['lastDrag']['drc']['after']")"
assert_eq "au relâchement, le geste écrit est une EXTRÉMITÉ" "$LK" "endpoint"
assert_eq "au relâchement, 2 entités ont bougé" "$LE" "2"
assert_eq "au relâchement, 1 voisin a suivi" "$LF" "1"
assert_eq "au relâchement, UNE seule transaction" "$LT" "1"
assert_eq "la connectivité a été MESURÉE" "$JR" "True"
assert_eq "le net était en 1 îlot" "$JB" "1"
assert_eq "le net est TOUJOURS en 1 îlot après l'étirement" "$JA" "1"
assert_eq "l'étirement n'a pas été refusé" "$JX" "False"
assert_eq "PCBDRC avant le geste" "$DB" "0"
assert_eq "PCBDRC après le geste" "$DF" "0"
D1="$(digest_now)"
assert_ne "le document a changé (le cuivre a bougé)" "$D1" "$D0"
shot "capture APRÈS le geste" "$OUT/ux2-3-apres.png"

# Le juge de la connectivité : le ratsnest du net, par la commande.
AFTER_NET="$(msgs "$(rpc exec "PCBRATSNEST NET $NET")" | grep -F "NET $NET " | head -1)"
assert_in "PCBRATSNEST sur $NET après le geste" "$AFTER_NET" "edges=0"
record PASS "ratsnest du net" "$AFTER_NET"

# ---- (5) UNDO : un geste, un Ctrl+Z -----------------------------------------
rpc exec "UNDO" >/dev/null
sleep 0.4
DU="$(digest_now)"
assert_eq "après UNDO, le digest géométrique est revenu à l'identique" "$DU" "$D0"

# ---- (6) le REFUS NOMMÉ, par un vrai geste de souris ------------------------
# Un segment de NetPIC24F_15 dont une extrémité tombe sur la pastille PIC24F.15 :
# l'étirer détacherait le net, donc le geste refuse — et le dit.
NET2="NetPIC24F_15"
SX=154.4625
SY=38.05
PICK2="$(msgs "$(rpc exec "PCBDRAG PICK $SX,$SY")" | grep 'PCBDRAG PICK' | head -1)"
assert_in "la presse saisit un SEGMENT" "$PICK2" "segment $NET2"
# Le point est à 20 mm du noeud précédent : au cadrage serré il serait HORS du
# canevas, et la presse tomberait sur un autre widget (mesuré au premier run).
rpc exec "ZOOM E" >/dev/null
sleep 0.4
view="$(rpc query view)"
sp=($(w2s "$view" "$SX" "$SY"))
in_canvas "${sp[0]}" "${sp[1]}" || die refus-cible "le point (${sp[0]}, ${sp[1]}) est hors du canevas"
SSTEP="$(python3 -c "import sys; print(max(5, int(round(1.0*float(sys.argv[1])))))" "$(scale_of "$view")")"
record PASS "cadrage du refus" "(${sp[0]}, ${sp[1]}) à $(scale_of "$view") px/mm, pas $SSTEP px"
xdotool mousemove "${sp[0]}" "${sp[1]}"
sleep 0.2
xdotool mousedown 1
sleep 0.15
xdotool mousemove $((sp[0] + SSTEP)) "${sp[1]}"
sleep 0.2
xdotool mouseup 1
sleep 0.4
ui="$(rpc query ui)"
RX="$(ui_get "$ui" "d['lastDrag']['refused']")"
RE="$(ui_get "$ui" "d['lastDrag']['error']")"
RT="$(ui_get "$ui" "d['lastDrag']['transactions']")"
RS="$(ui_get "$ui" "d['lastDrag']['kind']")"
assert_eq "le glisser de segment est REFUSÉ" "$RX" "True"
assert_eq "le refus ne publie AUCUNE transaction" "$RT" "0"
assert_eq "le refus nomme le geste" "$RS" "segment"
assert_in "le refus nomme l'objet" "$RE" "pad PIC24F.15"
assert_in "le refus nomme la règle" "$RE" "refused: moving this segment would detach net"
DR="$(digest_now)"
assert_eq "tracé intact : le digest n'a pas bougé" "$DR" "$D0"
shot "capture après le REFUS (rien n'a bougé)" "$OUT/ux2-4-refus.png"

print_table
[ "$FAILS" -eq 0 ] || exit 1
exit 0
