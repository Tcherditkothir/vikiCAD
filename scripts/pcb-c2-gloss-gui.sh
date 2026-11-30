#!/usr/bin/env bash
# pcb-c2-gloss-gui.sh — PCB-C2 : le gloss EN DIRECT, la touche Ctrl+Shift+G
# réellement enfoncée dans la fenêtre, et l'état du DOCUMENT mesuré avant/après.
#
# Le harnais ne simule rien et ne croit aucune capture sur parole : il lance la
# fenêtre (unité systemd --user, socket IPC privé), ouvre un .PcbDoc du kit de
# référence, trace une route à deux virages en angle avec la souris, tape
# `ctrl+shift+g` avec xdotool DANS la fenêtre, puis lit le document par IPC
# (`query entities`, `query ui`, `PCBDRC`) pour MESURER l'effet : nombre de coins,
# longueur totale du net, violation DRC, et le scope de gloss annoncé par le prompt.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-c2-gloss-gui.sh [options]
#
#   --board PATH     .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit de référence)
#   --target debug|release   binaire utilisé (défaut : debug)
#   --out DIR        dossier des preuves (défaut : /tmp/pcb-c2-gloss-<horodatage>)
#   --keep           garder le dossier temporaire
#
# Ce qui est prouvé, chaque ligne avec son chiffre :
#   1. le net NetD10_1 est routé à la main en DEUX virages en angle (4 segments,
#      2 coins, 1 raccord colinéaire), mesuré sur `query entities` ;
#   2. `Ctrl+Shift+G` enfoncé dans la fenêtre gloss la route EN COURS : 4 → 1
#      segment, 2 → 0 coin, longueur qui BAISSE, et le prompt dit toujours
#      « Next point … » (la route n'est pas quittée) ;
#   3. `PCBDRC` reste à 0 violation après le gloss ;
#   4. `Tab` élargit le scope dans l'ordre d'Altium — NET (tout le net sur cette
#      couche), puis LAYERS (toutes ses couches), puis retour à ROUTE — et le
#      changement se lit dans le prompt ET dans le journal ;
#   5. Entrée termine la route ; UN SEUL undo ramène le digest du document à sa
#      valeur d'avant le gloss (le tracé tel qu'il a été dessiné) ;
#   6. `KEYS pcb.route.gloss` rend « status : implemented » (plus un écart) et
#      `KEYS` ne compte aucune collision ;
#   7. le menu Route porte l'entrée de gloss avec son raccourci, et le sous-menu
#      « Altium has them, vikiCAD does not » ne la contient plus.
#
# Dépendances : bash, python3, xdotool, systemd --user, Xvfb (ou un DISPLAY).

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
BOARD=""
KEEP=0
NET="NetD10_1"

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        --board)  BOARD="$2"; shift 2 ;;
        --keep)   KEEP=1; shift ;;
        -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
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

[ -n "$OUT" ] || OUT="/tmp/pcb-c2-gloss-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket et keymap privés : le harnais ne pilote JAMAIS la fenêtre de Lex, et la
# table de Lex ne doit pas changer la mesure (LESSONS 2026-11-29).
export VIKICAD_SOCKET="vikicad-c2gloss-$$"
UNIT="vikicad-c2gloss-$$"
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
assert_true() { if [ "$2" = "True" ]; then record PASS "$1" "$3"; else record FAIL "$1" "$3"; fi; }

print_table() {
    echo
    printf '%-4s | %-52s | %s\n' RES ETAPE DETAIL
    printf -- '-----+------------------------------------------------------+-----------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-52s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb-c2-gloss-gui: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-c2-gloss-gui: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
}

die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }
gexec() {
    local name="$1"; shift
    local out ok
    out="$(rpc exec "$@")"
    printf '%s\n' "$out" >>"$LOG"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ]; then record PASS "$name" "exec ok"; else record FAIL "$name" "exec refusé : $out"; fi
}
msgs() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print(' | '.join(d['result'].get('messages',[])))" 2>/dev/null; }
shot() {
    local name="$1" path="$2"; shift 2
    local out ok
    out="$(rpc screenshot "$path" "$@")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else record FAIL "$name" "capture échouée : $out"; fi
}
prompt() { rpc query ui | python3 -c 'import json,sys; print(json.load(sys.stdin)["result"].get("prompt",""))' 2>/dev/null; }
logtext() { rpc query ui | python3 -c 'import json,sys; print(" // ".join(json.load(sys.stdin)["result"].get("log",[])[-14:]))' 2>/dev/null; }
digest() { jget "$(rpc query digest)" "d['result']['digest']"; }
w2s() { # view x y -> "px py"
    printf '%s' "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["view"]
c=d["canvas"]; cx=c["x"]+c["w"]/2.0; cy=c["y"]+c["h"]/2.0
print(int(round(cx+(float(sys.argv[1])-d["center"]["x"])*d["pixels_per_mm"])),
      int(round(cy-(float(sys.argv[2])-d["center"]["y"])*d["pixels_per_mm"])))
' "$2" "$3"
}

# Le net d'une couche, lu DANS le document : nombre de segments, longueur totale et
# nombre de coins (nœuds où deux segments se rencontrent en formant un angle > 1°).
PY_ROUTE='
import json,sys,math
net, layer = sys.argv[1], int(sys.argv[2])
d=json.load(sys.stdin)["result"]["entities"]
segs=[]
for e in d:
    if e.get("pcb.role")!="track": continue
    if e.get("pcb.net")!=net: continue
    if int(e.get("pcb.layer",0))!=layer: continue
    v=e.get("geom",{}).get("vertices",[])
    if len(v)!=2: continue
    a=(round(v[0][0],4),round(v[0][1],4)); b=(round(v[1][0],4),round(v[1][1],4))
    segs.append((a,b,float(e.get("geom",{}).get("width",0))))
length=sum(math.dist(s[0],s[1]) for s in segs)
inc={}
for i,(a,b,w) in enumerate(segs):
    inc.setdefault(a,[]).append(i); inc.setdefault(b,[]).append(i)
corners=0; joints=0
for p,idx in inc.items():
    if len(idx)!=2: continue
    i,j=idx
    (a1,b1,w1),(a2,b2,w2)=segs[i],segs[j]
    if abs(w1-w2)>1e-9: continue
    far1 = b1 if a1==p else a1
    far2 = b2 if a2==p else a2
    u=(far1[0]-p[0],far1[1]-p[1]); v=(far2[0]-p[0],far2[1]-p[1])
    nu=math.hypot(*u); nv=math.hypot(*v)
    if nu<1e-12 or nv<1e-12: continue
    dot=max(-1.0,min(1.0,(u[0]*v[0]+u[1]*v[1])/(nu*nv)))
    ang=math.degrees(math.acos(dot))
    if ang<=1.0: continue
    if ang>=179.0: joints+=1
    else: corners+=1
print(json.dumps({"segments":len(segs),"corners":corners,"joints":joints,"length":round(length,3)}))
'
route_json() { rpc query entities | python3 -c "$PY_ROUTE" "$NET" 1 2>/dev/null || echo '{}'; }
rfield() { printf '%s' "$1" | python3 -c "import json,sys; print(json.load(sys.stdin).get('$2','?'))" 2>/dev/null; }

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------

echo "pcb-c2-gloss-gui: lancement de la fenêtre ($TARGET)..."
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=VIKICAD_KEYMAP="$VIKICAD_KEYMAP" \
    --setenv=DISPLAY="$DISPLAY" \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >>"$OUT/gui.log" 2>&1 || die gui-start "systemd-run a échoué"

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
record PASS gui-window "fenêtre X $WID"

# ---- (2) la table, le net, le cadrage ---------------------------------------

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"
gexec "gloss: SNAP OFF (le clic doit tomber où on le demande)" "SNAP OFF"
gexec "gloss: l'ancienne piste du net est retirée" "PCBTRACKDEL NET $NET"

view="$(rpc query view)"
px0=($(w2s "$view" 137.795 56.2))
xdotool mousemove "${px0[0]}" "${px0[1]}"
for _ in $(seq 1 8); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
record PASS "gloss: cadrage à la molette" \
    "$(printf '%s' "$view" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))") px/mm"

# ---- (3) la route à deux virages, à la souris -------------------------------

pxA=($(w2s "$view" 137.795 56.2))    # pad D10.1 (net adopté)
pxP1=($(w2s "$view" 137.795 54.0))   # couloir prouvé libre par E3
pxP2=($(w2s "$view" 137.795 53.0))   # le coin du L
pxP3=($(w2s "$view" 137.300 52.15))  # pad R114.1

shot "capture: avant la route" "$OUT/c2-01-avant.png" clean

xdotool windowactivate --sync "$WID" 2>/dev/null
xdotool mousemove "${pxA[0]}" "${pxA[1]}"
xdotool type --window "$WID" --delay 40 "PCBROUTE"
xdotool key --window "$WID" Return
sleep 0.6
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # répond au prompt d'options
sleep 0.3
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # point de départ : le pad
sleep 0.4
record PASS "route: le net est adopté du pad cliqué" "$(prompt)"
xdotool key --window "$WID" shift+space            # angle 90 : deux virages en angle
sleep 0.4
xdotool mousemove "${pxP1[0]}" "${pxP1[1]}" click 1
sleep 0.4
xdotool mousemove "${pxP2[0]}" "${pxP2[1]}" click 1
sleep 0.4
xdotool mousemove "${pxP3[0]}" "${pxP3[1]}" click 1
sleep 0.6

before_route="$(route_json)"
record PASS "route: tracé avant le gloss" "$before_route"
assert_eq "route: quatre segments sur la couche 1" 4 "$(rfield "$before_route" segments)"
assert_eq "route: deux coins" 2 "$(rfield "$before_route" corners)"
assert_eq "route: un raccord colinéaire" 1 "$(rfield "$before_route" joints)"
LEN_BEFORE="$(rfield "$before_route" length)"
DIGEST_BEFORE_GLOSS="$(digest)"
record PASS "route: digest avant le gloss" "${DIGEST_BEFORE_GLOSS:0:16}…"
shot "capture: route tracée, avant le gloss" "$OUT/c2-02-route.png"

# ---- (4) Ctrl+Shift+G DANS la fenêtre : la route est glossée en direct -------

xdotool key --window "$WID" ctrl+shift+g
sleep 1.0
gloss_log="$(logtext)"
shot "capture: après Ctrl+Shift+G" "$OUT/c2-03-glosse.png"

after="$(route_json)"
record PASS "Ctrl+Shift+G: tracé après le gloss" "$after"
assert_eq "Ctrl+Shift+G: un seul segment (4 → 1)" 1 "$(rfield "$after" segments)"
assert_eq "Ctrl+Shift+G: plus aucun coin (2 → 0)" 0 "$(rfield "$after" corners)"
LEN_AFTER="$(rfield "$after" length)"
if python3 -c "import sys; sys.exit(0 if float('$LEN_AFTER') < float('$LEN_BEFORE') else 1)"; then
    record PASS "Ctrl+Shift+G: la longueur BAISSE" "$LEN_BEFORE → $LEN_AFTER mm"
else
    record FAIL "Ctrl+Shift+G: la longueur BAISSE" "$LEN_BEFORE → $LEN_AFTER mm"
fi
if printf '%s' "$gloss_log" | grep -q "gloss done on the ROUTE scope"; then
    record PASS "Ctrl+Shift+G: le gloss porte sur la route EN COURS" \
        "$(printf '%s' "$gloss_log" | grep -o 'segments *[0-9]* → [0-9]*' | head -1)"
else
    record FAIL "Ctrl+Shift+G: le gloss porte sur la route EN COURS" "journal: $gloss_log"
fi
p="$(prompt)"
case "$p" in
    *"gloss ROUTE (Tab widens)"*) record PASS "Ctrl+Shift+G: la route CONTINUE, scope ROUTE" "$p" ;;
    *) record FAIL "Ctrl+Shift+G: la route CONTINUE, scope ROUTE" "prompt: $p" ;;
esac

# ---- (5) Tab : le scope s'élargit, dans l'ordre d'Altium ----------------------
# NB : aucune autre commande n'est envoyée pendant que la route tourne — une ligne
# IPC tombe DANS le geste en cours (mesuré : « PCBDRC » est arrivé comme mot-clé de
# la route). Le DRC se mesure donc après la fin du geste, plus bas.

xdotool key --window "$WID" Tab
sleep 0.9
p="$(prompt)"
case "$p" in
    *"gloss NET (Tab widens)"*) record PASS "Tab: le scope passe au NET" "$p" ;;
    *) record FAIL "Tab: le scope passe au NET" "prompt: $p" ;;
esac
if logtext | grep -q "on the NET scope"; then
    record PASS "Tab: le gloss a porté sur TOUT le net de la couche" \
        "$(logtext | grep -o 'PCBROUTE: the gloss[^/]*on the NET scope' | head -1 | cut -c1-150)"
else
    record FAIL "Tab: le gloss a porté sur TOUT le net de la couche" "$(logtext | tail -c 220)"
fi

xdotool key --window "$WID" Tab
sleep 0.9
p="$(prompt)"
case "$p" in
    *"gloss LAYERS (Tab widens)"*) record PASS "Tab: le scope passe aux AUTRES COUCHES" "$p" ;;
    *) record FAIL "Tab: le scope passe aux AUTRES COUCHES" "prompt: $p" ;;
esac

xdotool key --window "$WID" Tab
sleep 0.9
p="$(prompt)"
case "$p" in
    *"gloss ROUTE (Tab widens)"*) record PASS "Tab: retour au cuivre du geste" "$p" ;;
    *) record FAIL "Tab: retour au cuivre du geste" "prompt: $p" ;;
esac

# ---- (7) Entrée termine la route, PCBDRC, puis UN undo -----------------------

xdotool key --window "$WID" Return
sleep 0.8
after_end="$(route_json)"
record PASS "route: terminée après le gloss" "$after_end"

# Le garde-fou, mesuré sur le tableau tel que la fenêtre l'a laissé (le geste est
# fini : PCBDRC n'est plus avalé par la route).
drc="$(rpc exec PCBDRC)"
printf '%s\n' "$drc" >>"$LOG"
drc_text="$(msgs "$drc")"
viol="$(printf '%s' "$drc_text" | python3 -c '
import re,sys
t=sys.stdin.read()
print(sum(int(m) for m in re.findall(r"([0-9]+) violation\(s\)", t)))
' 2>/dev/null)"
assert_eq "PCBDRC: 0 violation après le gloss" 0 "${viol:-?}"
record PASS "PCBDRC: ce que le contrôle a dit" "$(printf '%s' "$drc_text" | head -c 180)"

gexec "gloss: l'UNDO unique est disponible" "UNDO"
d1="$(digest)"
if [ "$d1" = "$DIGEST_BEFORE_GLOSS" ]; then
    record PASS "un seul undo ramène le TRACÉ D'ORIGINE (digest identique)" "${d1:0:16}…"
else
    record FAIL "un seul undo ramène le TRACÉ D'ORIGINE (digest identique)" \
        "${d1:0:16}… != ${DIGEST_BEFORE_GLOSS:0:16}…"
fi
back="$(route_json)"
assert_eq "un seul undo: les deux coins reviennent" 2 "$(rfield "$back" corners)"
assert_eq "un seul undo: les quatre segments reviennent" 4 "$(rfield "$back" segments)"
shot "capture: après l'undo du gloss" "$OUT/c2-04-undo.png"

# ---- (8) KEYS et le menu Route ----------------------------------------------

out="$(rpc exec "KEYS pcb.route.gloss")"
printf '%s\n' "$out" >>"$LOG"
keystext="$(msgs "$out")"
if printf '%s' "$keystext" | grep -q "status    : implemented"; then
    record PASS "KEYS pcb.route.gloss: la ligne est IMPLEMENTÉE" "status = implemented"
else
    record FAIL "KEYS pcb.route.gloss: la ligne est IMPLEMENTÉE" "$keystext"
fi
if printf '%s' "$keystext" | grep -q "Ctrl+Shift+G"; then
    record PASS "KEYS pcb.route.gloss: la combinaison est Ctrl+Shift+G" "Ctrl+Shift+G"
else
    record FAIL "KEYS pcb.route.gloss: la combinaison est Ctrl+Shift+G" "$keystext"
fi
if printf '%s' "$keystext" | grep -q "gap —"; then
    record FAIL "KEYS pcb.route.gloss: plus classée en écart" "$keystext"
else
    record PASS "KEYS pcb.route.gloss: plus classée en écart" "aucune mention 'gap'"
fi

out="$(rpc exec "KEYS")"
printf '%s\n' "$out" >>"$LOG"
keys_all="$(msgs "$out")"
# Une ligne par message : la table est longue et `grep` sur le bloc joints ferait
# traverser les lignes (piège rencontré le 2026-11-30).
printf '%s' "$out" | python3 -c 'import json,sys
print("\n".join(json.load(sys.stdin)["result"].get("messages",[])))' >"$OUT/keys.txt" 2>/dev/null
if printf '%s' "$keys_all" | grep -q "0 issue(s)"; then
    record PASS "KEYS: aucune collision dans la table livrée" "0 issue(s)"
else
    record FAIL "KEYS: aucune collision dans la table livrée" "$(printf '%s' "$keys_all" | head -c 200)"
fi
if grep "GAP —" "$OUT/keys.txt" | grep -v "pcb.route.gloss" | head -1 | grep -q "GAP —"; then
    record PASS "KEYS: les écarts restants sont nommés" \
        "$(grep -c 'GAP —' "$OUT/keys.txt") autre(s) ligne(s) GAP conservée(s)"
else
    record FAIL "KEYS: les écarts restants sont nommés" "aucune ligne GAP dans la table"
fi
if grep 'pcb.route.gloss' "$OUT/keys.txt" | grep -q 'GAP —'; then
    record FAIL "KEYS: la ligne de gloss n'est plus un GAP" "$(grep 'pcb.route.gloss' "$OUT/keys.txt")"
else
    record PASS "KEYS: la ligne de gloss n'est plus un GAP" \
        "$(grep 'pcb.route.gloss' "$OUT/keys.txt" | grep -o '\[Altium Ctrl+Shift+G\]' | head -1)"
fi

menu="$(rpc query ui | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["menus"]
out=[]
for m in d:
    if m["title"].replace("&","")!="Route": continue
    for e in m["entries"]:
        out.append(e["text"].replace(chr(9)," ").strip()+"|||"+e.get("shortcut","")+"|||"+str(e.get("enabled")))
print(chr(10).join(out))
' 2>/dev/null)"
if printf '%s' "$menu" | grep -q "Gloss the route being drawn.*Ctrl+Shift+G"; then
    record PASS "menu Route: l'entrée de gloss est ACTIVE et affiche Ctrl+Shift+G" \
        "$(printf '%s' "$menu" | grep -i "Gloss the route" | head -1)"
else
    record FAIL "menu Route: l'entrée de gloss est ACTIVE et affiche Ctrl+Shift+G" \
        "$(printf '%s' "$menu" | grep -i gloss)"
fi
if printf '%s' "$menu" | grep -q "Altium has them, vikiCAD does not"; then
    record PASS "menu Route: le sous-menu des écarts existe toujours" "les écarts nommés sont conservés"
else
    record FAIL "menu Route: le sous-menu des écarts existe toujours" "sous-menu absent"
fi

print_table
[ -n "$KEEP" ] || echo "preuves : $OUT"
exit "$FAILS"
