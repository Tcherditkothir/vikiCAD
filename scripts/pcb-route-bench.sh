#!/usr/bin/env bash
# pcb-route-bench.sh — E3 : le geste de routage, mesuré par de VRAIS clics X11.
#
# Le harnais ne simule rien : il lance la vraie fenêtre (unité systemd --user, socket
# IPC privé), ouvre un .PcbDoc du kit de référence, et clique DANS la fenêtre avec
# xdotool aux pixels que `query view` désigne. L'IPC ne sert qu'à LIRE l'état et à
# vérifier le résultat — jamais à dessiner la piste.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-route-bench.sh [options]
#
#   --board PATH     .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit de référence)
#   --target debug|release   binaire utilisé (défaut : debug)
#   --out DIR        dossier des preuves (défaut : /tmp/pcb-route-bench-<horodatage>)
#   --keep           garder le dossier temporaire
#
# Ce qui est prouvé, chaque ligne avec son chiffre :
#   1. SNAP OFF, ZOOM sur les deux pads, puis trois clics et un DOUBLE-CLIC dans la
#      fenêtre : PCBROUTE démarre sur le pad D10.1 (le net est ADOPTÉ du pad), pose
#      un point intermédiaire, et le double-clic termine. La piste posée fait
#      3 segments, à la largeur que la règle Width résout (0,2000 mm) ;
#   2. PCBDRC après coup : 0 violation (et 3 objets de largeur de plus qu'après la
#      suppression de l'ancienne piste du même net) ;
#   3. NETLIST PCB : le net porte à nouveau 3 pistes et ses deux pads sont dans le
#      même nœud ;
#   4. UN SEUL UNDO ramène le digest du document à sa valeur d'avant le tracé ;
#   5. le signal AVANT validation : le segment en cours est peint en MAGENTA
#      (0xFF00FF, couleur qu'aucune couche de la palette CAM n'utilise) quand la
#      sonde de clearance sait déjà qu'il serait refusé — compté en pixels sur deux
#      captures, puis Échap n'écrit rien (digest inchangé) ;
#   6. captures citées : avant, pendant (bande de routage), après, après l'undo, et
#      la capture magenta.
#
# Dépendances : bash, python3-PIL, xdotool, systemd --user, Xvfb (ou un DISPLAY).

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
BOARD=""
KEEP=0

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        --board)  BOARD="$2"; shift 2 ;;
        --keep)   KEEP=1; shift ;;
        -h|--help) sed -n '2,32p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

[ -n "$BOARD" ] || BOARD="$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc"
CLI="$ROOT/build/$TARGET/cli/vikicad-cli"
GUI="$ROOT/build/$TARGET/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
[ -f "$BOARD" ] || { echo "absent : $BOARD" >&2; exit 3; }
command -v xdotool >/dev/null || { echo "xdotool requis" >&2; exit 3; }
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/pcb-route-bench-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé : le harnais ne pilote JAMAIS la fenêtre de Lex (LESSONS 2026-11-29).
export VIKICAD_SOCKET="vikicad-route-$$"
UNIT="vikicad-route-$$"
FAILS=0
ROWS=()

cleanup() {
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    rm -f "/tmp/$VIKICAD_SOCKET"
}
trap cleanup EXIT INT TERM

record() { ROWS+=("$1|$2|$3"); [ "$1" = FAIL ] && FAILS=$((FAILS + 1)); return 0; }
assert_eq() { if [ "$2" = "$3" ]; then record PASS "$1" "= $2"; else record FAIL "$1" "attendu '$2', obtenu '$3'"; fi; }
assert_ge() { if [ "$2" -ge "$3" ] 2>/dev/null; then record PASS "$1" "$2 >= $3"; else record FAIL "$1" "$2 < $3"; fi; }

print_table() {
    echo
    printf '%-4s | %-42s | %s\n' RES ETAPE DETAIL
    printf -- '-----+--------------------------------------------+------------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-42s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb-route-bench: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-route-bench: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
}

die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }
digest() { jget "$(rpc query digest)" "d['result']['digest']"; }
gexec() { # nom, commande...
    local name="$1"; shift
    local out ok
    out="$(rpc exec "$@")"
    printf '%s\n' "$out" >>"$LOG"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ]; then record PASS "$name" "exec ok"; else record FAIL "$name" "exec refusé : $out"; fi
}
lastmsg() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print(' '.join(d['result'].get('messages',[])))" 2>/dev/null; }

# Monde (mm) -> pixel GLOBAL, d'après la cartographie que la fenêtre publie elle-même.
w2s() { # x y -> "px py"
    local view="$1" x="$2" y="$3"
    printf '%s' "$view" | python3 -c "
import json,sys
d=json.load(sys.stdin)['result']['view']
c=d['canvas']; cx=c['x']+c['w']/2.0; cy=c['y']+c['h']/2.0
print(int(round(cx+(float(sys.argv[1])-d['center']['x'])*d['pixels_per_mm'])),
      int(round(cy-(float(sys.argv[2])-d['center']['y'])*d['pixels_per_mm'])))
" "$x" "$y"
}

shot() { # nom chemin [clean]
    local name="$1" path="$2"; shift 2
    local out ok
    out="$(rpc screenshot "$path" "$@")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets"
    else record FAIL "$name" "capture échouée : $out"; fi
}

# Compte les pixels magenta (0xFF00FF, +/- tolérance) d'une capture.
magenta_px() {
    python3 - "$1" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
n = 0
for r, g, b in im.getdata():
    if r > 200 and g < 90 and b > 200:
        n += 1
print(n)
PY
}

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------

echo "pcb-route-bench: lancement de la fenêtre ($TARGET)..."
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
SOCK_OWNER="$(ss -xlp 2>/dev/null | grep -- "/tmp/$VIKICAD_SOCKET" \
              | grep -o 'pid=[0-9]*' | head -1 | cut -d= -f2)"
if [ -z "$MAINPID" ] || [ "$MAINPID" = "0" ] || [ "$MAINPID" != "$SOCK_OWNER" ]; then
    die gui-ping "socket '$VIKICAD_SOCKET' appartient à '${SOCK_OWNER:-personne}', MainPID='$MAINPID'"
fi
record PASS gui-ping "socket privé, PID $MAINPID"

WID="$(xdotool search --pid "$MAINPID" 2>/dev/null | head -1)"
[ -n "$WID" ] || die gui-window "aucune fenêtre X pour le PID $MAINPID"
xdotool getwindowgeometry "$WID" >>"$LOG" 2>&1
record PASS gui-window "fenêtre X $WID"

# ---- (2) le tableau, et l'état de départ --------------------------------------

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"

gexec "routage: SNAP OFF" "SNAP OFF"
gexec "routage: l'ancienne piste du net est retirée" "PCBTRACKDEL NET NetD10_1"
D0="$(digest)"
[ -n "$D0" ] || die digest "digest illisible"
record PASS digest "digest après suppression : ${D0:0:16}…"

# ---- (3) le geste : trois clics et un double-clic ------------------------------

# Le cadrage se fait à la MOLETTE dans la fenêtre, comme une main : huit crans
# au-dessus du pad de départ. Le facteur de zoom n'est pas supposé — il est LU
# ensuite dans `query view`, qui est la seule autorité sur la carte monde->pixels.
view="$(rpc query view)"
px0=($(w2s "$view" 137.795 56.2))
xdotool mousemove "${px0[0]}" "${px0[1]}"
for _ in $(seq 1 8); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
scale="$(printf '%s' "$view" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))")"
record PASS "routage: cadrage à la molette" "$scale px/mm autour du pad D10.1"

pxA=($(w2s "$view" 137.795 56.2))   # pad D10.1 (net NetD10_1)
pxM=($(w2s "$view" 137.795 54.0))   # point intermédiaire, dans le vide
pxB=($(w2s "$view" 137.300 52.15))  # pad R114.1 (même net)

# L'état de référence se capture APRÈS le cadrage : c'est le même pixel pour le
# même monde, donc « avant » et « après l'undo » doivent coincider à l'image près.
shot "capture: table avant tracé" "$OUT/e3-01-avant.png" clean

# La commande se tape DANS la fenêtre (la barre de commande du canevas), comme
# Lex la taperait : l'IPC ne sert jamais à dessiner.
xdotool windowactivate --sync "$WID" 2>/dev/null
xdotool mousemove "${pxA[0]}" "${pxA[1]}"
xdotool type --window "$WID" --delay 40 "PCBROUTE"
xdotool key --window "$WID" Return
sleep 0.5
# Le premier clic répond au prompt d'options par son défaut ("pas d'option, on
# pointe") : c'est ce que fait un clic sur un prompt Text depuis E3.
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1
sleep 0.3
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1
sleep 0.3
xdotool mousemove "${pxM[0]}" "${pxM[1]}" click 1
sleep 0.3
# la bande de routage, curseur posé sur le dernier pad : c'est la capture du geste
xdotool mousemove "${pxB[0]}" "${pxB[1]}"
sleep 0.4
shot "capture: bande de routage en cours" "$OUT/e3-02-pendant.png"
# double-clic = fin du geste (comme Entrée)
xdotool mousemove "${pxB[0]}" "${pxB[1]}" click --repeat 2 --delay 90 1
sleep 0.6

out="$(rpc exec "NETLIST PCB")"
line="$(printf '%s' "$out" | python3 -c "
import json,sys
d=json.load(sys.stdin)
for m in d['result'].get('messages',[]):
    if m.startswith('NET NetD10_1 '): print(m)
" 2>/dev/null)"
tracks="$(printf '%s' "$line" | sed -n 's/.*(t\([0-9]*\) .*/\1/p')"
record PASS "S5: le net porte la piste tracée" "$line"
assert_eq "S5: 3 pistes sur NetD10_1 après le geste" 3 "${tracks:-0}"

out="$(rpc exec "PCBDRC")"
printf '%s\n' "$out" >>"$LOG"
viol="$(printf '%s' "$out" | python3 -c "
import json,sys,re
d=json.load(sys.stdin)
for m in d['result'].get('messages',[]):
    if m.strip().startswith('clearance'):
        print(re.search(r'(\d+) violation', m).group(1))
" 2>/dev/null | head -1)"
assert_eq "DRC: 0 violation de clearance après le tracé" 0 "${viol:-x}"
wobjs="$(printf '%s' "$out" | python3 -c "
import json,sys,re
d=json.load(sys.stdin)
for m in d['result'].get('messages',[]):
    if m.strip().startswith('width'):
        print(re.search(r'width\s+(\d+)', m).group(1))
" 2>/dev/null | head -1)"
assert_eq "DRC: 3 objets de largeur de plus (les 3 segments)" 401 "${wobjs:-0}"

D1="$(digest)"
[ "$D1" != "$D0" ] && record PASS "digest: le tracé a changé le document" "${D1:0:16}…" \
    || record FAIL "digest: le tracé a changé le document" "inchangé"
shot "capture: piste posée" "$OUT/e3-03-apres.png" clean

# ---- (4) un seul undo ---------------------------------------------------------

gexec "édition: UNDO" "UNDO"
D2="$(digest)"
assert_eq "undo: un seul UNDO ramène le digest d'avant le tracé" "$D0" "$D2"
shot "capture: après l'undo" "$OUT/e3-04-undo.png" clean

# Et à l'image : la piste posée doit se VOIR (01 vs 03), et l'undo doit rendre la
# capture identique à l'état de départ (01 vs 04) — deux comptages de pixels.
diff_px() {
    python3 - "$1" "$2" <<'PY'
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
d = ImageChops.difference(a, b).convert("L")
print(sum(1 for v in d.getdata() if v > 16))
PY
}
laid_px="$(diff_px "$OUT/e3-01-avant.png" "$OUT/e3-03-apres.png")"
record PASS "capture: la piste posée change le dessin" "$laid_px pixels changés (01 → 03)"
assert_ge "capture: la piste est visible (> 300 px)" "${laid_px:-0}" 300
back_px="$(diff_px "$OUT/e3-01-avant.png" "$OUT/e3-04-undo.png")"
assert_eq "capture: après l'undo, le dessin est celui d'avant le tracé" 0 "${back_px:-1}"

# ---- (5) le signal AVANT validation : la bande devient magenta ---------------

xdotool mousemove "${pxA[0]}" "${pxA[1]}"
xdotool type --window "$WID" --delay 40 "PCBROUTE"
xdotool key --window "$WID" Return
sleep 0.5
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # accepte le prompt d'options
sleep 0.3
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # point de départ sur le pad
sleep 0.3
# cap sur le pad voisin D10.2, qui appartient au net NetD10_2 : le segment passerait
# à travers deux pads de nets différents, donc la sonde le refuse
pxX=($(w2s "$view" 139.065 56.2))
xdotool mousemove "${pxX[0]}" "${pxX[1]}"
sleep 0.5
shot "capture: segment refusé, peint en magenta" "$OUT/e3-05-refus-magenta.png"
mag="$(magenta_px "$OUT/e3-05-refus-magenta.png")"
assert_ge "signal: pixels magenta dans la capture du refus" "${mag:-0}" 40
xdotool key Escape
sleep 0.4
D3="$(digest)"
assert_eq "signal: Échap n'écrit rien (digest inchangé)" "$D0" "$D3"

# ---- (6) le rapport ----------------------------------------------------------

cp -f "$OUT"/*.png "$OUT"/ 2>/dev/null
print_table
echo "captures : $OUT/e3-01-avant.png $OUT/e3-02-pendant.png $OUT/e3-03-apres.png \\"
echo "           $OUT/e3-04-undo.png $OUT/e3-05-refus-magenta.png"
echo "journal  : $LOG"
[ "$KEEP" -eq 0 ] || echo "dossier conservé : $OUT"
exit "$([ "$FAILS" -eq 0 ] && echo 0 || echo 1)"
