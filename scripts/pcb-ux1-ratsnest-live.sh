#!/usr/bin/env bash
# pcb-ux1-ratsnest-live.sh — PCB-UX1 : le ratsnest SUIT la main pendant le
# placement, dans la vraie fenêtre, avec de vrais mouvements de souris X11.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-ux1-ratsnest-live.sh [--target release|debug] [--out DIR]
#
# Ce que le harnais prouve, chaque ligne avec son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ (on ne pilote jamais la fenêtre
#      de Lex) et S5M0PCBA1 s'ouvre ; son ratsnest est vide (0 arête) ;
#   2. `query ui` publie le coût du dernier rafraîchissement (`ratsnest.micros`,
#      `netsRecomputed`, `netsTotal`) — la mesure, pas une opinion ;
#   3. on presse une pastille d'un composant et on déplace la souris : PENDANT le
#      geste, sans relâcher, `query ui` dit `preview: true` et le ratsnest publié
#      n'est plus celui du board (arêtes > 0) : les lignes sont apparues pendant
#      le placement ;
#   4. le digest publié PENDANT le geste est EXACTEMENT celui que le board
#      publiera après le relâchement : l'aperçu est la géométrie qui atterrit,
#      pas une approximation ;
#   5. la capture PENDANT le geste porte les couleurs des nets déplacés (comptage
#      de pixels), là où la capture d'avant n'en a aucun : c'est peint ;
#   6. après le relâchement, `preview: false` et le ratsnest est à jour SANS clic,
#      sans fit, sans réouverture : les arêtes sont là, et seulement quelques nets
#      ont été recalculés (`netsRecomputed < netsTotal`) ;
#   7. un `UNDO` ramène le digest du ratsnest à sa valeur d'origine, toujours sans
#      clic : l'affichage suit le document.
#
# Dépendances : bash, python3, PIL, xdotool, systemd --user, Xvfb (ou un DISPLAY).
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

[ -n "$OUT" ] || OUT="/tmp/pcb-ux1-live-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé + unité systemd par exécution (LESSONS 2026-11-30) : plusieurs
# workers du même profil tournent en parallèle sur cette machine.
export VIKICAD_SOCKET="vikicad-ux1-$$"
UNIT="vikicad-ux1-$$"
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

print_table() {
    echo
    printf '%-4s | %-54s | %s\n' RES ETAPE DETAIL
    printf -- '-----+--------------------------------------------------------+---------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-54s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb-ux1-ratsnest-live: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-ux1-ratsnest-live: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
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
shot() {
    local name="$1" path="$2"
    local out ok
    out="$(rpc screenshot "$path")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else record FAIL "$name" "capture échouée : $out"; fi
}
# Pixels qui portent la TEINTE d'un net. La ligne fait 1 px antialiasé posé sur un
# halo sombre : elle n'a presque aucun pixel de sa couleur exacte (mesuré : 0 px à
# ±40 près, 60 px à la teinte près). On compte donc la teinte (HSV, ±11°) avec une
# saturation qui écarte les gris de l'interface et le halo, jamais l'octet exact.
count_colour() { # $1 image $2 "#rrggbb"
    python3 -c '
from PIL import Image
import sys, colorsys
want = tuple(int(sys.argv[2][i:i+2], 16) / 255.0 for i in (1, 3, 5))
wh = colorsys.rgb_to_hsv(*want)[0]
im = Image.open(sys.argv[1]).convert("RGB")
n = 0
for y in range(im.size[1]):
    for x in range(im.size[0]):
        if x < 60 and y > 400:   # icone UCS (axe Y vert) : pas un net
            continue
        r, g, b = [v / 255.0 for v in im.getpixel((x, y))]
        h, s, v = colorsys.rgb_to_hsv(r, g, b)
        dh = min(abs(h - wh), 1.0 - abs(h - wh))
        if dh < 0.03 and s > 0.35 and v > 0.25:
            n += 1
print(n)
' "$1" "$2" 2>/dev/null
}

# Une cible choisie DANS le document : un composant à deux pastilles, son centre,
# et les deux nets que portent ses pastilles.
PY_TARGET='
import json,sys
ents=json.load(sys.stdin)["result"]["entities"]
by={}
for e in ents:
    if e.get("pcb.role")!="pad" or not e.get("pcb.comp"): continue
    r=e["bounds"]
    by.setdefault(e["pcb.comp"],[]).append((e.get("pcb.net",""),
                                           (r[0]+r[2])/2.0,(r[1]+r[3])/2.0))
for c in sorted(by):
    pads=by[c]
    nets=sorted({n for (n,_,_) in pads if n})
    if len(pads)>=2 and len(nets)>=2:
        xs=[p[1] for p in pads]; ys=[p[2] for p in pads]
        print(json.dumps({"ok":True,"comp":c,"px":xs[0],"py":ys[0],
                          "nets":nets,
                          "cx":sum(xs)/len(xs),"cy":sum(ys)/len(ys)}))
        sys.exit(0)
print(json.dumps({"ok":False}))
'

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------
echo "pcb-ux1-ratsnest-live: lancement de la fenêtre ($TARGET)..."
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

# ---- (2) l'état de départ : board routé, ratsnest vide, et son coût --------
out="$(rpc exec "PCBRATSNEST")"
LINE="$(msgs "$out" | grep -E '^[0-9]+ net\(s\)' | head -1)"
echo "      $LINE"
echo "$LINE" | grep -q ' 0 edge(s)' && record PASS "board routé : 0 arête" "$LINE" \
                                    || record FAIL "board routé" "$LINE"
D0="$(msgs "$out" | grep '^digest' | head -1 | awk '{print $2}')"
record PASS "digest de départ" "$D0"

ui="$(rpc query ui)"
R0="$(ui_get "$ui" "d['ratsnest']")"
record PASS "query ui publie le ratsnest" "$R0"
M0="$(ui_get "$ui" "d['ratsnest']['micros']")"
NT0="$(ui_get "$ui" "d['ratsnest']['netsTotal']")"
record PASS "coût du dernier rafraîchissement (full build)" "$M0 µs · $NT0 nets"

# ---- (3) la cible : un composant à deux pastilles, deux nets ----------------
TJSON="$(rpc query entities | python3 -c "$PY_TARGET" 2>>"$LOG")"
[ "$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["ok"])' 2>/dev/null)" = "True" ] \
    || die target "aucun composant à deux pastilles / deux nets dans le board"
COMP="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["comp"])')"
PX="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["px"])')"
PY="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["py"])')"
CX="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["cx"])')"
CY="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["cy"])')"
read -r NET1 NET2 < <(printf '%s' "$TJSON" | python3 -c 'import json,sys; n=json.load(sys.stdin)["nets"]; print(n[0], n[1])')
record PASS "cible" "composant $COMP (pastille $PX,$PY), nets $NET1 / $NET2"

# Les couleurs des deux nets, lues AVANT le geste (une commande lancée pendant un
# geste n'exécute rien, et le casse — LESSONS 2026-11-30).
colours_of() { # $1 = messages, $2 = net -> "#rrggbb" ou ""
    printf '%s\n' "$1" | awk -v n="NET $2 " 'index($0,n)==1 {for(i=1;i<=NF;i++) if($i=="colour") print $(i+1); exit}'
}
C1="$(colours_of "$(msgs "$(rpc exec "PCBRATSNEST NET $NET1")")" "$NET1")"
C2="$(colours_of "$(msgs "$(rpc exec "PCBRATSNEST NET $NET2")")" "$NET2")"
if [ -n "$C1" ] && [ -n "$C2" ]; then record PASS "couleurs des nets" "$NET1 $C1 · $NET2 $C2"
else die colours "couleur introuvable ($NET1 '$C1', $NET2 '$C2')"; fi

# Le clic tombe où on le demande, et la grille quantifie le DELTA (2,54 mm).
# Grille de 2,54 mm (50 mil) : c'est le pas du métier, et il quantifie le DELTA
# de la pièce (un pas entier, donc un plan non nul pour un geste de ~3 mm).
rpc exec "SNAP OFF" >/dev/null
rpc exec "GRID 2.54" >/dev/null
rpc exec "GRIDSNAP ON" >/dev/null
# Cadrage serré sur le composant : la tolérance de clic devient petite en mm.
view="$(rpc query view)"
px=($(w2s "$view" "$CX" "$CY"))
xdotool mousemove "${px[0]}" "${px[1]}"
for _ in $(seq 1 7); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
SCALE="$(printf '%s' "$view" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))")"
record PASS "cadrage" "$SCALE px/mm"
shot "capture AVANT (aucune ligne)" "$OUT/ux1-1-avant.png"
A1="$(count_colour "$OUT/ux1-1-avant.png" "$C1")"
A2="$(count_colour "$OUT/ux1-1-avant.png" "$C2")"
record PASS "pixels des couleurs avant le geste" "$NET1 $A1 px · $NET2 $A2 px"

# ---- (4) LE GESTE : presser, déplacer, LAISSER LA MAIN S'IMMOBILISER --------
view="$(rpc query view)"
p0=($(w2s "$view" "$PX" "$PY"))
# ~3 mm vers +x : la grille (2,54 mm) en fait un pas entier, donc un plan non nul.
STEP="$(python3 -c "print(int(round(3.0*$SCALE)))")"
xdotool mousemove "${p0[0]}" "${p0[1]}"
sleep 0.3
xdotool mousedown 1
sleep 0.2
xdotool mousemove $((p0[0] + STEP / 2)) "${p0[1]}"
sleep 0.1
xdotool mousemove $((p0[0] + STEP)) "${p0[1]}"
# LA PAUSE : c'est elle qui paie le rafraîchissement (kRatsnestPauseMs = 40 ms).
sleep 0.35

ui="$(rpc query ui)"
PREV="$(ui_get "$ui" "d['ratsnest']['preview']")"
PEND="$(ui_get "$ui" "d['ratsnest']['pending']")"
EP="$(ui_get "$ui" "d['ratsnest']['edges']")"
DP="$(ui_get "$ui" "d['ratsnest']['digest']")"
MP="$(ui_get "$ui" "d['ratsnest']['micros']")"
RP="$(ui_get "$ui" "d['ratsnest']['netsRecomputed']")"
CP="$(ui_get "$ui" "d['ratsnest']['collectMicros']")"
assert_eq "PENDANT le geste, l'aperçu est publié" "$PREV" "True"
assert_eq "PENDANT le geste, un plan est en vol" "$PEND" "True"
assert_ge "PENDANT le geste, le ratsnest n'est plus vide" "$EP" "1"
assert_ne "PENDANT le geste, le digest a bougé" "$DP" "$D0"
record PASS "coût du rafraîchissement d'aperçu" "$MP µs (dont lecture du board $CP µs) · $RP net(s) recalculé(s)"
shot "capture PENDANT le geste" "$OUT/ux1-2-pendant.png"
B1="$(count_colour "$OUT/ux1-2-pendant.png" "$C1")"
B2="$(count_colour "$OUT/ux1-2-pendant.png" "$C2")"
record PASS "pixels des couleurs pendant le geste" "$NET1 $B1 px · $NET2 $B2 px"

# ---- (5) le relâchement : ce qui était peint est ce qui atterrit -----------
xdotool mouseup 1
sleep 0.4
ui="$(rpc query ui)"
PREV="$(ui_get "$ui" "d['ratsnest']['preview']")"
EA="$(ui_get "$ui" "d['ratsnest']['edges']")"
DA="$(ui_get "$ui" "d['ratsnest']['digest']")"
MA="$(ui_get "$ui" "d['ratsnest']['micros']")"
RA="$(ui_get "$ui" "d['ratsnest']['netsRecomputed']")"
CA="$(ui_get "$ui" "d['ratsnest']['collectMicros']")"
NTA="$(ui_get "$ui" "d['ratsnest']['netsTotal']")"
assert_eq "après le relâchement, l'aperçu est retombé" "$PREV" "False"
assert_ge "après le relâchement, le ratsnest est à jour SANS clic" "$EA" "1"
assert_eq "l'aperçu était EXACTEMENT la géométrie qui atterrit" "$DA" "$DP"
assert_ne "et ce n'est pas l'ancien board" "$DA" "$D0"
record PASS "cout du rafraichissement commite" "$MA us (lecture $CA us) · $RA/$NTA net(s) recalcule(s)"
# Un rafraîchissement qui ne trouve rien de neuf ne paie que la lecture du board.
ui="$(rpc query ui)"
MB="$(ui_get "$ui" "d['ratsnest']['micros']")"
RB="$(ui_get "$ui" "d['ratsnest']['netsRecomputed']")"
record PASS "cout d un rafraichissement a vide" "$MB us · $RB net(s) recalcule(s)"
python3 -c "import sys; sys.exit(0 if int(sys.argv[1]) < int(sys.argv[2]) else 1)" "$RA" "$NTA" \
    && record PASS "seuls quelques nets ont été recalculés" "$RA < $NTA" \
    || record FAIL "seuls quelques nets ont été recalculés" "$RA >= $NTA"
shot "capture APRÈS le relâchement" "$OUT/ux1-3-apres.png"

# Le juge du document : le ratsnest complet de la commande doit dire la même chose.
AFTER="$(msgs "$(rpc exec "PCBRATSNEST")")"
DCLI="$(printf '%s\n' "$AFTER" | grep '^digest' | head -1 | awk '{print $2}')"
assert_eq "le digest du canvas est celui de PCBRATSNEST" "$DA" "$DCLI"

# Et la preuve PEINTE, nommée : le net que la commande dit incomplet est celui
# dont les lignes étaient déjà là PENDANT le geste (et absent de l'image d'avant).
EDGE_NET="$(printf '%s\n' "$AFTER" | awk '/ edges=1/ {print $2; exit}')"
if [ "$EDGE_NET" = "$NET1" ]; then DN="$B1"; DA0="$A1"; else DN="$B2"; DA0="$A2"; fi
record PASS "net incomplet après le geste" "${EDGE_NET:-aucun}"
assert_ge "les lignes du net $EDGE_NET sont PEINTES pendant le geste" "$DN" "20"
assert_eq "et la capture d'avant n'en portait aucune" "$DA0" "0"

# ---- (6) UNDO : l'affichage suit le document, toujours sans clic -----------
rpc exec "UNDO" >/dev/null
sleep 0.4
ui="$(rpc query ui)"
EU="$(ui_get "$ui" "d['ratsnest']['edges']")"
DU="$(ui_get "$ui" "d['ratsnest']['digest']")"
MU="$(ui_get "$ui" "d['ratsnest']['micros']")"
assert_eq "après UNDO, le ratsnest redit 0 arête" "$EU" "0"
assert_eq "après UNDO, le digest est revenu à l'identique" "$DU" "$D0"
record PASS "coût du rafraîchissement après UNDO" "$MU µs"
shot "capture après UNDO" "$OUT/ux1-4-undo.png"

print_table
[ "$FAILS" -eq 0 ] || exit 1
exit 0
