#!/usr/bin/env bash
# sch-drag-proof.sh — t_c6b2fa73 : glisser un symbole sur une FEUILLE de
# schéma avec de VRAIS mouvements de souris X11 dans la vraie fenêtre, et
# mesurer l'effet dans le document, pas sur une capture.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/sch-drag-proof.sh [options]
#
#   --target debug|release   binaire utilisé (défaut : debug)
#   --out DIR                dossier des preuves (défaut : /tmp/sch-drag-proof-<ts>)
#   --keep                   garder le dossier temporaire
#
# Ce que le harnais prouve, chaque ligne avec son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ et la feuille est construite
#      par les commandes du produit (WIRE + SYMBOL), donc sideOf() == Sheet ;
#   2. `query ui` publie le geste AVANT (schDrag.active = false), PENDANT
#      (active = true, preview.entities > 0, transaction.commitsOnRelease) ;
#   3. un glissement réel de ~5,08 mm déplace le symbole d'AUTANT (lu sur
#      les bornes de l'entité, pas dans un message) ;
#   4. le relâchement publie lastSchDrag {kind,target,delta,refused,transactions:1} ;
#   5. UN SEUL UNDO ramène les bornes ET le digest du document à l'origine ;
#   6. l'aperçu peint PENDANT le geste diffère de la scène sans geste (> 500 px) ;
#   7. captures citées : avant, PENDANT (aperçu visible), après, après undo.
#
# Dépendances : bash, python3, xdotool, systemd --user, Xvfb (ou un DISPLAY).

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
KEEP=0

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        --keep)   KEEP=1; shift ;;
        -h|--help) sed -n '2,28p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

CLI="$ROOT/build/$TARGET/cli/vikicad-cli"
GUI="$ROOT/build/$TARGET/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
command -v xdotool >/dev/null || { echo "xdotool requis" >&2; exit 3; }
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/sch-drag-proof-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé + unité systemd par exécution (plusieurs workers du même profil
# tournent en parallèle : un stop partagé tuerait la fenêtre d'un autre).
export VIKICAD_SOCKET="vikicad-sch-drag-$$"
UNIT="vikicad-sch-drag-$$"
FAILS=0
ROWS=()

cleanup() {
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    rm -f "/tmp/$VIKICAD_SOCKET"
    if [ "$KEEP" -eq 0 ]; then rm -rf "$OUT"; fi
}
trap cleanup EXIT INT TERM

record() { ROWS+=("$1|$2|$3"); [ "$1" = FAIL ] && FAILS=$((FAILS + 1)); return 0; }
assert_eq() { if [ "$2" = "$3" ]; then record PASS "$1" "= $2"; else record FAIL "$1" "attendu '$2', obtenu '$3'"; fi; }
assert_ge() { if python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) >= float(sys.argv[2]) else 1)" "$2" "$3"; then
        record PASS "$1" "$2 >= $3"; else record FAIL "$1" "attendu >= $3, obtenu $2"; fi; }
assert_near() { if python3 -c "import sys; sys.exit(0 if abs(float(sys.argv[1]) - float(sys.argv[2])) <= float(sys.argv[3]) else 1)" "$2" "$3" "$4"; then
        record PASS "$1" "$2 ~ $3 (tol $4)"; else record FAIL "$1" "obtenu $2, attendu $3 (tol $4)"; fi; }

print_table() {
    echo
    printf '%-4s | %-52s | %s\n' RES ETAPE DETAIL
    printf -- '-----+------------------------------------------------------+---------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-52s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "sch-drag-proof: TOUT VERT (${#ROWS[@]} vérifications) · preuves dans $OUT"
    else echo "sch-drag-proof: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications · preuves dans $OUT"; fi
}
die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }
digest() { jget "$(rpc query digest)" "d['result']['digest']"; }
ui_json() { rpc query ui; }
ui_get() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; print($2)" 2>/dev/null; }
gexec() {
    local name="$1"; shift
    local out ok
    out="$(rpc exec "$@")"
    printf '%s\n' "$out" >>"$LOG"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ]; then record PASS "$name" "exec ok"; else record FAIL "$name" "exec refusé : $out"; fi
}
shot() {
    local name="$1" path="$2"; shift 2
    local out ok
    out="$(rpc screenshot "$path" "$@")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else record FAIL "$name" "capture échouée : $out"; fi
}
w2s() { # $1 = view json, $2 x, $3 y -> "px py"
    printf '%s' "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["view"]
c=d["canvas"]; cx=c["x"]+c["w"]/2.0; cy=c["y"]+c["h"]/2.0
print(int(round(cx+(float(sys.argv[1])-d["center"]["x"])*d["pixels_per_mm"])),
      int(round(cy-(float(sys.argv[2])-d["center"]["y"])*d["pixels_per_mm"])))
' "$2" "$3"
}
pixdiff() {
    python3 -c '
from PIL import Image
import sys
a = Image.open(sys.argv[1]).convert("L")
b = Image.open(sys.argv[2]).convert("L")
if a.size != b.size:
    print(-1); sys.exit(0)
flat = getattr(a, "get_flattened_data", None)
pa, pb = (list(flat()), list(b.get_flattened_data())) if flat else (list(a.getdata()), list(b.getdata()))
print(sum(1 for x, y in zip(pa, pb) if abs(x - y) > 12))
' "$1" "$2"
}
# Bornes [minx,miny,maxx,maxy] de l'insert R1, lues dans le document.
boundsR1() {
    rpc query entities | python3 -c '
import json,sys
for e in json.load(sys.stdin)["result"]["entities"]:
    if e.get("type")=="insert" and e.get("geom",{}).get("attrs",{}).get("DESIGNATOR")=="R1":
        print(" ".join(str(x) for x in e["bounds"])); break
' 2>>"$LOG"
}

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------

echo "sch-drag-proof: lancement de la fenêtre ($TARGET)..."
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
record PASS gui-ping "socket privé, PID $MAINPID"
WID="$(xdotool search --pid "$MAINPID" 2>/dev/null | head -1)"
[ -n "$WID" ] || die gui-window "aucune fenêtre X pour le PID $MAINPID"
xdotool windowactivate --sync "$WID" 2>>"$LOG" || true
record PASS gui-window "fenêtre X $WID"

# ---- (2) une feuille RÉELLE, construite par le produit ----------------------

gexec "snap objet OFF (clic là où on le demande)" "SNAP OFF"
gexec "grille de SNAP inactive" "GRIDSNAP OFF"
gexec "un fil (sch.role=wire -> sideOf = Sheet)" "WIRE 0,0 20,0"
gexec "un symbole R1 à (30,0)" "SYMBOL R 30,0 0 NONE R1"
side="$(ui_get "$(ui_json)" "d['mode']['doc']")"
assert_eq "le document est bien une FEUILLE" "$side" "schematic"

# Cadrage : zoomer un peu sur le symbole pour que 5,08 mm fasse assez de pixels.
view="$(rpc query view)"
px=($(w2s "$view" "30" "0"))
xdotool mousemove "${px[0]}" "${px[1]}"
for _ in $(seq 1 4); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
scale="$(printf '%s' "$view" | python3 -c 'import json,sys; print(round(json.load(sys.stdin)["result"]["view"]["pixels_per_mm"],3))')"
record PASS "cadrage à la molette" "$scale px/mm"

B0="$(boundsR1)"
[ -n "$B0" ] || die bounds "R1 introuvable dans la feuille"
D0="$(digest)"
record PASS "état de départ" "digest ${D0:0:20}… · R1 bounds [$B0]"

# `query ui` publie le geste AVANT qu'il commence.
live="$(ui_json)"
liveActive="$(ui_get "$live" "d['schDrag']['active']")"
assert_eq "schDrag publié avant le geste (active=false)" "$liveActive" "False"
shot "capture: avant le glissement" "$OUT/01-avant.png" window

# ---- (3) un VRAI glisser de souris : press / move / (capture) / release -----

px=($(w2s "$(rpc query view)" "30" "0"))
dx="$(python3 -c 'import json,sys; print(int(round(5.08*float(sys.argv[1]))))' "$scale")"
X0="${px[0]}"; Y0="${px[1]}"; X1=$((X0 + dx))

xdotool mousemove "$X0" "$Y0"
sleep 0.15
xdotool mousedown 1
sleep 0.15
xdotool mousemove "$X1" "$Y0"
sleep 0.35  # laisse le paintEvent peindre l'aperçu

geste="$(ui_json)"
gActive="$(ui_get "$geste" "d['schDrag']['active']")"
gKind="$(ui_get "$geste" "d['schDrag']['kind']")"
gRef="$(ui_get "$geste" "d['schDrag']['ref']")"
gPreview="$(ui_get "$geste" "d['schDrag']['preview']['entities']")"
gCommit="$(ui_get "$geste" "d['schDrag']['transaction']['commitsOnRelease']")"
gOpen="$(ui_get "$geste" "d['schDrag']['transaction']['open']")"
assert_eq "pendant: le geste est en cours" "$gActive" "True"
assert_eq "pendant: la cible est un symbole" "$gKind" "symbol"
assert_eq "pendant: c'est bien R1" "$gRef" "R1"
assert_ge "pendant: l'aperçu porte des entités" "$gPreview" 1
assert_eq "pendant: la transaction s'ouvrira au relâchement" "$gCommit" "True"
assert_eq "pendant: RIEN n'est encore écrit (transaction fermée)" "$gOpen" "False"
shot "capture: PENDANT le glissement (aperçu peint)" "$OUT/02-pendant.png" window

xdotool mouseup 1
sleep 0.4

# lastSchDrag est un objet : on relit ses champs par une requête fraîche.
lastJ="$(ui_json)"
lKind="$(ui_get "$lastJ" "d['lastSchDrag']['kind']")"
lRefused="$(ui_get "$lastJ" "d['lastSchDrag']['refused']")"
lTx="$(ui_get "$lastJ" "d['lastSchDrag']['transactions']")"
lUndo="$(ui_get "$lastJ" "d['lastSchDrag']['undo']")"
lDeltaX="$(ui_get "$lastJ" "d['lastSchDrag']['delta'][0]")"
lEntities="$(ui_get "$lastJ" "d['lastSchDrag']['entities']")"
assert_eq "relâchement: kind" "$lKind" "symbol"
assert_eq "relâchement: non refusé" "$lRefused" "False"
assert_eq "relâchement: UNE seule transaction" "$lTx" "1"
assert_eq "relâchement: undo = SCHDRAG" "$lUndo" "SCHDRAG"
assert_ge "relâchement: des entités ont bougé" "$lEntities" 1
assert_near "relâchement: delta x ≈ 5,08 mm" "$lDeltaX" "5.08" "0.6"

B1="$(boundsR1)"
shiftX="$(python3 -c 'import sys; a=list(map(float,sys.argv[1].split())); b=list(map(float,sys.argv[2].split())); print(round(b[0]-a[0],4))' "$B0" "$B1")"
assert_near "le symbole a vraiment bougé du delta (bornes)" "$shiftX" "5.08" "0.6"
shot "capture: après le glissement (géométrie)" "$OUT/03-apres.png" window

# ---- (4) un seul UNDO remet TOUT --------------------------------------------

gexec "un seul UNDO" "UNDO"
D1="$(digest)"
assert_eq "un seul undo ramène le digest d'origine" "$D1" "$D0"
B2="$(boundsR1)"
assert_eq "un seul undo ramène les bornes d'origine" "$B2" "$B0"
shot "capture: même scène après undo" "$OUT/04-undo.png" window

# ---- (5) l'aperçu était bien PEINT ------------------------------------------

changed="$(pixdiff "$OUT/02-pendant.png" "$OUT/04-undo.png")"
assert_ge "l'aperçu peint diffère de la scène sans geste (pixels)" "$changed" 500

echo
print_table
[ "$FAILS" -eq 0 ] || exit 1
exit 0
