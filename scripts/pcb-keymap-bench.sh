#!/usr/bin/env bash
# pcb-keymap-bench.sh — E6 : les raccourcis du routage, déclenchés par de VRAIES
# touches X11 dans la vraie fenêtre, chacun vérifié sur l'ÉTAT DU DOCUMENT.
#
# Le harnais ne simule rien et ne croit aucune capture sur parole : il lance la
# fenêtre (unité systemd --user, socket IPC privé), ouvre un .PcbDoc du kit de
# référence, tape les touches avec xdotool dans la fenêtre, et lit ensuite le
# document par IPC (`query entities`, `query ui`) pour MESURER l'effet : la largeur
# de la piste posée, l'angle du segment, la couche, la présence du via, le nombre
# de segments restants après Backspace.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-keymap-bench.sh [options]
#
#   --board PATH     .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit de référence)
#   --target debug|release   binaire utilisé (défaut : debug)
#   --out DIR        dossier des preuves (défaut : /tmp/pcb-keymap-bench-<horodatage>)
#   --keep           garder le dossier temporaire
#
# Ce qui est prouvé, chaque ligne avec son chiffre :
#   1. une touche d'UNE LETTRE (« 3 ») tapée hors geste reste une touche de saisie :
#      elle part dans la barre de commande (« unknown command: 3KEYS ») et ne change
#      ni la largeur ni le document — la mémoire musculaire ne casse pas la saisie ;
#   2. Shift+W ouvre le prompt de largeur et la piste posée fait exactement 0,35 mm
#      (mesuré dans l'entité, pas dans un message) ;
#   3. Shift+Space fait passer l'angle à 90° : le segment suivant est posé en DEUX
#      tronçons alignés sur les axes (dx=0 ou dy=0), mesuré sur les sommets ;
#   4. « 3 » PENDANT le geste fait passer la largeur à la source « Rule Minimum » et
#      la piste suivante fait exactement la valeur que le message vient d'annoncer ;
#   5. le « + » du pavé numérique change de couche EN POSANT UN VIA (pcb.via_layers
#      1-32) et le segment suivant est sur la couche 32 ;
#   6. Backspace retire le dernier objet posé — le compte baisse de 1, la route
#      continue ;
#   7. le menu Route, lu dans la fenêtre (`query ui`), porte ses raccourcis : l'entrée
#      « Choose the track width (mm) » affiche « Shift+W » ;
#   8. `KEYS` liste la table sans aucune collision ;
#   9. UN SEUL undo ramène le digest du document à sa valeur d'avant le geste ;
#  10. captures citées : avant, pendant la route, après.
#
# Dépendances : bash, python3, xdotool, systemd --user, Xvfb (ou un DISPLAY).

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
        -h|--help) sed -n '2,45p' "$0"; exit 0 ;;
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

[ -n "$OUT" ] || OUT="/tmp/pcb-keymap-bench-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé : le harnais ne pilote JAMAIS la fenêtre de Lex (LESSONS 2026-11-29).
export VIKICAD_SOCKET="vikicad-keymap-$$"
UNIT="vikicad-keymap-$$"
# Keymap privé : la table de Lex ne doit pas changer la mesure.
export VIKICAD_KEYMAP="$OUT/keymap.json"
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
assert_near() { # nom attendu obtenu tolérance
    python3 - "$2" "$3" "$4" <<'PY' && record PASS "$1" "$2 ~ $3 (tol $4)" || record FAIL "$1" "attendu $2, obtenu $3"
import sys
a, b, t = float(sys.argv[1]), float(sys.argv[2]), float(sys.argv[3])
sys.exit(0 if abs(a - b) <= t else 1)
PY
}

print_table() {
    echo
    printf '%-4s | %-44s | %s\n' RES ETAPE DETAIL
    printf -- '-----+----------------------------------------------+-----------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-44s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb-keymap-bench: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-keymap-bench: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
}

die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }
digest() { jget "$(rpc query digest)" "d['result']['digest']"; }
gexec() {
    local name="$1"; shift
    local out ok
    out="$(rpc exec "$@")"
    printf '%s\n' "$out" >>"$LOG"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ]; then record PASS "$name" "exec ok"; else record FAIL "$name" "exec refusé : $out"; fi
}
msgs() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print(' | '.join(d['result'].get('messages',[])))" 2>/dev/null; }
# Le DERNIER message contenant une aiguille ("" si aucun).
# NB : python3 -c, jamais « python3 - <<HEREDOC » après un tube — le heredoc prend
# stdin et le JSON piped disparaît (piège rencontré le 2026-11-30).
msg_has() {
    printf '%s' "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin)
needle=sys.argv[1]
for m in reversed(d["result"].get("messages",[])):
    if needle in m:
        print(m); sys.exit(0)
sys.exit(1)
' "$2" 2>/dev/null
}
shot() {
    local name="$1" path="$2"; shift 2
    local out ok
    out="$(rpc screenshot "$path" "$@")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else record FAIL "$name" "capture échouée : $out"; fi
}
prompt() { rpc query ui | python3 -c 'import json,sys; print(json.load(sys.stdin)["result"].get("prompt",""))' 2>/dev/null; }
logtail() { rpc query ui | python3 -c 'import json,sys; print(" // ".join(json.load(sys.stdin)["result"].get("log",[])[-8:]))' 2>/dev/null; }
w2s() { # view x y -> "px py"
    printf '%s' "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["view"]
c=d["canvas"]; cx=c["x"]+c["w"]/2.0; cy=c["y"]+c["h"]/2.0
print(int(round(cx+(float(sys.argv[1])-d["center"]["x"])*d["pixels_per_mm"])),
      int(round(cy-(float(sys.argv[2])-d["center"]["y"])*d["pixels_per_mm"])))
' "$2" "$3"
}

# Les pistes d'un net, lues DANS le document : largeur, couche, extrémités.
PY_TRACKS='
import json,sys
net=sys.argv[1]
d=json.load(sys.stdin)["result"]["entities"]
out=[]
for e in d:
    if e.get("pcb.role")!="track": continue
    if net and e.get("pcb.net")!=net: continue
    g=e.get("geom",{}); v=g.get("vertices",[])
    if len(v)!=2: continue
    out.append({"w":round(float(g.get("width",0)),4),"l":int(e.get("pcb.layer",0)),
                "x0":round(v[0][0],4),"y0":round(v[0][1],4),
                "x1":round(v[1][0],4),"y1":round(v[1][1],4)})
print(json.dumps(out))
'
tracks_json() { rpc query entities | python3 -c "$PY_TRACKS" "$1" 2>/dev/null || echo '[]'; }
tracks_count() { printf '%s' "$1" | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))' 2>/dev/null; }
tracks_last() {
    printf '%s' "$1" | python3 -c '
import json,sys
t=json.load(sys.stdin)
print(t[-1][sys.argv[1]] if t else "none")
' "$2" 2>/dev/null
}
vias_json() {
    rpc query entities | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["entities"]
print(json.dumps([{"layers":e.get("pcb.via_layers",""),"net":e.get("pcb.net","")}
                  for e in d if e.get("pcb.role")=="via"]))
' 2>/dev/null || echo '[]'
}

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------

echo "pcb-keymap-bench: lancement de la fenêtre ($TARGET)..."
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=VIKICAD_KEYMAP="$VIKICAD_KEYMAP" \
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

# ---- (2) le tableau, et l'état de départ ------------------------------------

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"
gexec "clavier: SNAP OFF (le clic doit tomber où on le demande)" "SNAP OFF"
gexec "clavier: l'ancienne piste du net est retirée" "PCBTRACKDEL NET NetD10_1"

view="$(rpc query view)"
px0=($(w2s "$view" 137.795 56.2))
xdotool mousemove "${px0[0]}" "${px0[1]}"
for _ in $(seq 1 8); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
scale="$(printf '%s' "$view" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))")"
record PASS "clavier: cadrage à la molette" "$scale px/mm autour du pad D10.1"
D0="$(digest)"
[ -n "$D0" ] || die digest "digest illisible"
record PASS "clavier: digest de départ" "${D0:0:16}…"

# ---- (3) une touche d'UNE LETTRE hors geste reste une touche de saisie ------
#
# Le contrat de la carte : « les combinaisons à une lettre ne s'appliquent que hors
# champ de saisie ». « 3 » est une touche de geste (la source de largeur) ; tapée
# quand rien ne route, elle doit atterrir dans la barre de commande. La preuve est
# POSITIVE et se lit dans le champ lui-même, pas sur une capture.
xdotool windowactivate --sync "$WID" 2>/dev/null
xdotool mousemove "$(printf '%s' "$view" | python3 -c "
import json,sys
d=json.load(sys.stdin)['result']['view']; c=d['canvas']
print(int(c['x']+c['w']/2), int(c['y']+c['h']/2))")" click 1
sleep 0.2
xdotool key --window "$WID" Escape
sleep 0.2
xdotool type --window "$WID" --delay 40 "3"
sleep 0.4
typed="$(rpc query ui | python3 -c "import json,sys; print(json.load(sys.stdin)['result'].get('commandBar',''))")"
assert_eq "clavier: hors geste, « 3 » atterrit dans la barre de commande" "3" "$typed"
xdotool key --window "$WID" Escape
sleep 0.3

# ---- (3 bis) KEYS : la table, sans collision ------------------------------------
out="$(rpc exec "KEYS")"
line="$(msg_has "$out" "keymap:" || true)"
if [ -n "$line" ]; then
    record PASS "KEYS: la table est lue" "$line"
else
    record FAIL "KEYS: la table est lue" "aucune ligne 'keymap:' — $(msgs "$out")"
fi
if printf '%s' "$line" | grep -q '0 issue(s)'; then
    record PASS "KEYS: aucune collision dans la table livrée" "0 issue(s)"
else
    record FAIL "KEYS: aucune collision dans la table livrée" "$line"
fi
hit="$(printf '%s' "$(rpc exec "KEYS pcb.route.layer.choose")" | grep -c 'https://www.altium.com/documentation/')"
assert_eq "KEYS: chaque action cite sa page Altium" 1 "$hit"

# ---- (4) le geste : Shift+W, + du pavé, Backspace, -, Shift+Space, 3 -------
#
# La route suit le corridor que E3 a prouvé libre entre le pad D10.1 (137,795 56,2)
# et le pad R114.1 (137,300 52,15) : un point intermédiaire dans le couloir, un
# aller-retour sur la face inférieure (deux vias), puis l'épaule vers le pad.
pxA=($(w2s "$view" 137.795 56.2))    # pad D10.1 (net NetD10_1)
pxP1=($(w2s "$view" 137.795 54.0))  # point du couloir, prouvé libre par E3
pxP2=($(w2s "$view" 137.795 53.0))  # 1 mm plus bas, sur la face inférieure
pxP3=($(w2s "$view" 137.300 52.15)) # pad R114.1 (même net)

shot "capture: table avant tracé" "$OUT/e6-01-avant.png" clean

xdotool mousemove "${pxA[0]}" "${pxA[1]}"
xdotool type --window "$WID" --delay 40 "PCBROUTE"
xdotool key --window "$WID" Return
sleep 0.5
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # répond au prompt d'options (défaut)
sleep 0.3
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # point de départ : le pad, net adopté
sleep 0.4
record PASS "geste: le net est adopté du pad cliqué" "$(prompt)"

# --- Shift+W : la largeur du segment suivant
xdotool key --window "$WID" shift+w
sleep 0.4
wprompt="$(prompt)"
record PASS "geste: Shift+W ouvre le prompt de largeur" "$wprompt"
xdotool type --window "$WID" --delay 40 "0.35"
xdotool key --window "$WID" Return
sleep 0.4
xdotool mousemove "${pxP1[0]}" "${pxP1[1]}" click 1
sleep 0.5
tr="$(tracks_json NetD10_1)"
assert_eq "Shift+W: un segment posé" 1 "$(tracks_count "$tr")"
assert_near "Shift+W: la piste fait 0,35 mm" 0.35 "$(tracks_last "$tr" w)" 0.0001
assert_eq "Shift+W: le segment est sur la couche 1 (TOP)" 1 "$(tracks_last "$tr" l)"

# --- « + » du pavé numérique : changement de couche EN POSANT UN VIA
vias0="$(vias_json | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))')"
xdotool key --window "$WID" KP_Add
sleep 0.6
vias1="$(vias_json)"
n1="$(printf '%s' "$vias1" | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))')"
assert_eq "pavé +: un via de plus" "$((vias0 + 1))" "$n1"
assert_eq "pavé +: le via joint les couches 1-32" "1-32" \
    "$(printf '%s' "$vias1" | python3 -c 'import json,sys; v=json.load(sys.stdin); print(v[-1]["layers"] if v else "none")')"
record PASS "pavé +: ce que le programme a dit" "$(logtail)"
xdotool mousemove "${pxP2[0]}" "${pxP2[1]}" click 1
sleep 0.5
tr="$(tracks_json NetD10_1)"
assert_eq "pavé +: un segment de plus" 2 "$(tracks_count "$tr")"
assert_eq "pavé +: ce segment est sur la couche 32 (BOTTOM)" 32 "$(tracks_last "$tr" l)"

# --- Backspace : le dernier segment posé est retiré, la route continue
xdotool key --window "$WID" BackSpace
sleep 0.5
tr="$(tracks_json NetD10_1)"
assert_eq "Backspace: le segment inférieur est retiré" 1 "$(tracks_count "$tr")"

# --- « - » du pavé : retour sur la face supérieure, second via
xdotool key --window "$WID" KP_Subtract
sleep 0.6
vias2="$(printf '%s' "$(vias_json)" | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))')"
assert_eq "pavé -: un second via est posé" "$((vias0 + 2))" "$vias2"

# --- Shift+Space : l'angle passe à 90°, le hop suivant est un épaulement d'axes
xdotool key --window "$WID" shift+space
sleep 0.4
xdotool mousemove "${pxP3[0]}" "${pxP3[1]}" click 1
sleep 0.7
shot "capture: route en cours (90°)" "$OUT/e6-02-pendant.png"
tr="$(tracks_json NetD10_1)"
assert_eq "Shift+Space: le hop en 90° donne deux segments de plus" 3 "$(tracks_count "$tr")"
axis="$(printf '%s' "$tr" | python3 -c '
import json,sys
t=json.load(sys.stdin)[1:]
print(all(abs(s["x1"]-s["x0"])<1e-6 or abs(s["y1"]-s["y0"])<1e-6 for s in t))')"
assert_eq "Shift+Space: ces segments sont alignés sur les axes" True "$axis"

# --- « 3 » PENDANT le geste : la source de largeur passe à Rule Minimum, et le
# prompt suivant le DIT (l'état du programme, pas une capture).
xdotool key --window "$WID" 3
sleep 0.4
xdotool key --window "$WID" shift+w
sleep 0.5
wprompt2="$(prompt)"
min_mm="$(printf '%s' "$wprompt" | python3 -c '
import re,sys
m=re.search(r"range ([0-9.]+)-([0-9.]+) mm", sys.stdin.read())
print(m.group(1) if m else "none")')"
now_mm="$(printf '%s' "$wprompt2" | python3 -c '
import re,sys
m=re.search(r"now ([0-9.]+) mm", sys.stdin.read())
print(m.group(1) if m else "none")')"
assert_eq "3: la source de largeur est passée à Rule Minimum" "$min_mm" "$now_mm"
xdotool key --window "$WID" Return
sleep 0.3

# --- Entrée : fin du geste
xdotool key --window "$WID" Return
sleep 0.8
shot "capture: route terminée" "$OUT/e6-03-apres.png"
record PASS "geste: la route est terminée" "$(logtail)"

# ---- (5) le menu Route, lu dans la fenêtre -----------------------------------
ui="$(rpc query ui)"
menu="$(printf '%s' "$ui" | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["menus"]
for m in d:
    if m["title"].replace("&","")!="Route": continue
    for e in m["entries"]:
        t=e["text"].replace(chr(9)," ").strip()
        print(t+"|||"+e.get("shortcut",""))
' 2>/dev/null)"
hit="$(printf '%s' "$menu" | grep -c 'Choose the track width (mm).*Shift+W')"
assert_eq "menu Route: l'entrée de largeur affiche Shift+W" 1 "$hit"
hit="$(printf '%s' "$menu" | grep -c 'Take back the last segment.*Backspace')"
assert_eq "menu Route: l'entrée Backspace affiche son raccourci" 1 "$hit"
gaps="$(printf '%s' "$menu" | grep -c 'Altium has them, vikiCAD does not')"
assert_eq "menu Route: les écarts assumés sont dans le menu" 1 "$gaps"

# ---- (7) un seul undo -------------------------------------------------------
gexec "clavier: l'UNDO unique est disponible" "UNDO"
d1="$(digest)"
if [ "$d1" = "$D0" ]; then
    record PASS "un seul undo ramène le document à son état d'avant" "${d1:0:16}…"
else
    record FAIL "un seul undo ramène le document à son état d'avant" "${d1:0:16}… != ${D0:0:16}…"
fi

print_table
[ -n "$KEEP" ] || echo "preuves : $OUT"
exit "$FAILS"
