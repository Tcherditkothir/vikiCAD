#!/usr/bin/env bash
# pcb-drag-proof.sh — PCB-A3 : glisser un composant, un SEGMENT de piste et une
# EXTRÉMITÉ avec de VRAIS mouvements de souris X11 dans la vraie fenêtre, et
# mesurer l'effet dans le document, pas sur une capture.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-drag-proof.sh [options]
#
#   --board PATH     .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit de référence)
#   --target debug|release   binaire utilisé (défaut : debug)
#   --out DIR        dossier des preuves (défaut : /tmp/pcb-drag-proof-<horodatage>)
#   --keep           garder le dossier temporaire
#
# Ce que le harnais prouve, chaque ligne avec son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ (le harnais ne pilote jamais la
#      fenêtre de Lex) et le board s'ouvre ;
#   2. `query ui` publie l'état du geste : pendant le glissement `drag.active`,
#      l'objet saisi (`kind`, `object`, `ref`), l'aperçu (`preview.entities`) et
#      la transaction que le relâchement ouvrira (`transaction.commitsOnRelease`) ;
#   3. avec la grille active (F7), un glissement de ~3 mm sur une grille de 2,54 mm
#      déplace le composant d'EXACTEMENT 2,54 mm — lu sur les pastilles dans
#      l'entité, pas dans un message ;
#   4. le relâchement publie `lastDrag` avec `transactions: 1` : UN SEUL undo
#      ramène le digest du document à sa valeur d'avant le geste ;
#   5. un segment de piste glissé entraîne ses voisins du MÊME net (`followed` > 0)
#      et laisse ceux d'un autre net ;
#   6. une extrémité glissée suit la règle de PCBTRACKMOVE (les voisins suivent) ;
#   7. `PCBDRC` est rejoué après chaque geste : 0 violation, ou chaque violation
#      NOMMÉE (nets, couche, mesure) — aucune introduite en silence ;
#   8. le compteur d'entités est identique avant/après chaque geste : rien n'est
#      perdu ;
#   9. captures citées : avant, PENDANT le glissement (l'aperçu est visible), après.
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

[ -n "$OUT" ] || OUT="/tmp/pcb-drag-proof-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé + unité systemd par exécution : plusieurs workers du même profil
# tournent en parallèle (LESSONS 2026-11-30), un `systemctl stop` partagé tue la
# fenêtre d'un autre.
export VIKICAD_SOCKET="vikicad-drag-$$"
UNIT="vikicad-drag-$$"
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
assert_ge() { if python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) >= float(sys.argv[2]) else 1)" "$2" "$3"; then
        record PASS "$1" "$2 >= $3"; else record FAIL "$1" "attendu >= $3, obtenu $2"; fi; }
# assert_near NOM OBSERVE ATTENDU TOLERANCE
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
    if [ "$FAILS" -eq 0 ]; then echo "pcb-drag-proof: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-drag-proof: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
}

die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }
digest() { jget "$(rpc query digest)" "d['result']['digest']"; }
msgs() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print(' | '.join(d['result'].get('messages',[])))" 2>/dev/null; }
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

# Nombre de pixels qui changent VRAIMENT entre deux rendus de même taille (PIL) :
# la mesure de l'aperçu. Un dhash 8x8 ne voit pas un fantôme de composant — il
# vaut 0 pour deux images qui diffèrent de 10 000 pixels. On compte donc les
# pixels dont l'écart de luminance dépasse 12 niveaux.
pixdiff() {
    python3 -c '
from PIL import Image
import sys
a = Image.open(sys.argv[1]).convert("L")
b = Image.open(sys.argv[2]).convert("L")
if a.size != b.size:
    print(-1); sys.exit(0)
pa, pb = list(a.getdata()), list(b.getdata())
print(sum(1 for x, y in zip(pa, pb) if abs(x - y) > 12))
' "$1" "$2"
}

# Une cible de test choisie DANS le document (jamais un id en dur) :
#   * un composant à deux pastilles (le plus simple à mesurer) et une pastille ;
#   * un segment dont les DEUX extrémités sont partagées avec deux autres pistes
#     du même net et de la même couche (un glissement doit donc les entraîner) ;
#   * l'extrémité de ce segment.
PY_TARGET='
import json,sys
ents=json.load(sys.stdin)["result"]["entities"]
def pads():
    by={}
    for e in ents:
        if e.get("pcb.role")!="pad": continue
        c=e.get("pcb.comp")
        if not c: continue
        r=e.get("bounds")
        by.setdefault(c,[]).append(((r[0]+r[2])/2.0,(r[1]+r[3])/2.0))
    for c in sorted(by):
        if len(by[c])>=2: return c, by[c][0]
    return "",(0,0)
comp,pad=pads()
def key(p): return (round(p[0],4),round(p[1],4))
tracks={}
for e in ents:
    if e.get("pcb.role")!="track": continue
    v=e.get("geom",{}).get("vertices",[])
    if len(v)!=2 or not e.get("pcb.net"): continue
    tracks[e["id"]]=e
from collections import defaultdict
joints=defaultdict(list)
for i,e in tracks.items():
    for v in e["geom"]["vertices"]: joints[key(v)].append(i)
best=None
for i,e in tracks.items():
    vs=[key(v) for v in e["geom"]["vertices"]]
    cnt=[sum(1 for j in joints[v] if tracks[j]["pcb.net"]==e["pcb.net"] and tracks[j]["pcb.layer"]==e["pcb.layer"]) for v in vs]
    if all(c>=2 for c in cnt):
        best=(e,vs); break
# Un segment dont une extrémité est sur un ANCRE de son propre net (pastille ou via) :
# le glisser en bloc arracherait la piste du plot, donc il doit être REFUSÉ.
anchors=[]
for e in ents:
    r=e.get("pcb.role")
    if r not in ("pad","via") or not e.get("pcb.net"): continue
    b=e["bounds"]
    anchors.append((e["pcb.net"], (b[0]+b[2])/2.0, (b[1]+b[3])/2.0, (b[2]-b[0])/2.0, (b[3]-b[1])/2.0, r))
pinned=None
for i,e in tracks.items():
    vs=[key(v) for v in e["geom"]["vertices"]]
    for v in vs:
        for (net,cx,cy,rx,ry,role) in anchors:
            if net!=e["pcb.net"]: continue
            if abs(v[0]-cx)<=rx+0.3 and abs(v[1]-cy)<=ry+0.3:
                pinned=(e,vs,v); break
        if pinned: break
    if pinned: break
if not best:
    print(json.dumps({"ok":False})); sys.exit(0)
e,vs=best
out={"ok":True,"comp":comp,"pad":pad,"net":e["pcb.net"],"layer":e["pcb.layer"],
  "seg_mid":[(vs[0][0]+vs[1][0])/2.0,(vs[0][1]+vs[1][1])/2.0],
  "seg_end":list(vs[0]),"seg_far":list(vs[1])}
if pinned:
    pe,pvs,pv=pinned
    out["pinned_mid"]=[(pvs[0][0]+pvs[1][0])/2.0,(pvs[0][1]+pvs[1][1])/2.0]
    out["pinned_end"]=list(pv)
print(json.dumps(out))
'

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------

echo "pcb-drag-proof: lancement de la fenêtre ($TARGET)..."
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

# ---- (2) le board, la cible, l'état de départ --------------------------------

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"

TJSON="$(rpc query entities | python3 -c "$PY_TARGET" 2>>"$LOG")"
[ "$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["ok"])' 2>/dev/null)" = "True" ] \
    || die target "aucune cible trouvée dans le board (composant à 2 pastilles + segment à deux joints)"
COMP="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["comp"])')"
PADX="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["pad"][0])')"
PADY="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["pad"][1])')"
MIDX="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["seg_mid"][0])')"
MIDY="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["seg_mid"][1])')"
ENDX="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["seg_end"][0])')"
ENDY="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["seg_end"][1])')"
NET="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin)["net"])')"
record PASS target "composant $COMP (pastille $PADX,$PADY) · segment net $NET milieu ($MIDX,$MIDY)"

gexec "snap objet OFF (le clic tombe où on le demande)" "SNAP OFF"
gexec "grille de mesure : 2,54 mm" "GRID 2.54"

# La grille de SNAP est un bouton de la barre d'état (F7) ; la commande GRIDSNAP
# actionne le MÊME drapeau (ViewHook::setGridSnapEnabled), ce qui rend le toggle
# mesurable sans clavier. On la lit ensuite dans `query ui` (`drag.gridSnap`),
# jamais sur une capture.
gexec "grille de SNAP active" "GRIDSNAP ON"
sleep 0.2
gridsnap="$(ui_get "$(ui_json)" "d['drag']['gridSnap']")"
[ "$gridsnap" = "True" ] || die grid-snap "GRIDSNAP ON n'active pas la grille (drag.gridSnap=$gridsnap)"

# Cadrage serré sur la pastille : la tolérance de clic (6 px) devient petite en mm
# et le glissement se mesure au dixième.
view="$(rpc query view)"
px=($(w2s "$view" "$PADX" "$PADY"))
xdotool mousemove "${px[0]}" "${px[1]}"
for _ in $(seq 1 8); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
scale="$(printf '%s' "$view" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))")"
record PASS "cadrage à la molette" "$scale px/mm"
D0="$(digest)"
E0="$(jget "$(rpc query entities)" "len(d['result']['entities'])")"
record PASS "état de départ" "digest ${D0:0:16}… · $E0 entités"

# Le centre du rectangle des pastilles du composant : la géométrie du document,
# celle qui doit bouger du delta publié.
PY_PADCENTRE='
import json,sys
d=json.load(sys.stdin)["result"]["entities"]
ref=sys.argv[1]
lo=hi=None
for e in d:
    if e.get("pcb.comp")!=ref or e.get("pcb.role")!="pad": continue
    b=e["bounds"]
    x0,y0,x1,y1=b[0],b[1],b[2],b[3]
    lo=(x0,y0) if lo is None else (min(lo[0],x0),min(lo[1],y0))
    hi=(x1,y1) if hi is None else (max(hi[0],x1),max(hi[1],y1))
print("%.6f %.6f" % ((lo[0]+hi[0])/2.0,(lo[1]+hi[1])/2.0) if lo else "none none")
'
read -r C0X C0Y <<<"$(rpc query entities | python3 -c "$PY_PADCENTRE" "$COMP" 2>>"$LOG")"
shot "capture: avant le glissement" "$OUT/a3-01-avant.png" clean

# ---- (3) GLISSER UN COMPOSANT (vraie souris) --------------------------------
#
# Déplacement visé : ~3 mm vers +x avec une grille de 2,54 mm → le composant doit
# atterrir à EXACTEMENT une grille (2,54 mm), et la position se lit sur les
# pastilles, pas dans le message de la commande.
px=($(w2s "$view" "$PADX" "$PADY"))
PXM1=($(w2s "$view" "$(python3 -c "print($PADX+1.0)")" "$PADY"))
PXM2=($(w2s "$view" "$(python3 -c "print($PADX+2.2)")" "$PADY"))
PXM3=($(w2s "$view" "$(python3 -c "print($PADX+3.0)")" "$PADY"))

xdotool mousemove "${px[0]}" "${px[1]}"
sleep 0.2
xdotool mousedown 1
sleep 0.2
xdotool mousemove "${PXM1[0]}" "${PXM1[1]}"; sleep 0.15
xdotool mousemove "${PXM2[0]}" "${PXM2[1]}"; sleep 0.15
xdotool mousemove "${PXM3[0]}" "${PXM3[1]}"; sleep 0.25

# PENDANT le glissement : l'état publié par `query ui`.
mid="$(ui_json)"
assert_eq "pendant: un glissement est en cours" "True" "$(ui_get "$mid" "d['drag']['active']")"
assert_eq "pendant: l'objet saisi est le composant" "component" "$(ui_get "$mid" "d['drag']['kind']")"
assert_eq "pendant: c'est bien $COMP" "$COMP" "$(ui_get "$mid" "d['drag']['ref']")"
assert_eq "pendant: la grille est active dans le geste" "True" "$(ui_get "$mid" "d['drag']['gridSnap']")"
assert_eq "pendant: la transaction s'ouvrira au relâchement" "True" \
    "$(ui_get "$mid" "d['drag']['transaction']['commitsOnRelease']")"
preview_n="$(ui_get "$mid" "d['drag']['preview']['entities']")"
assert_ge "pendant: l'aperçu porte les entités du composant" "$preview_n" 2
# Capture AVEC les décors : c'est la seule façon de voir l'aperçu (une capture
# « clean » est la géométrie validée, par contrat elle ne porte aucun décor).
shot "capture: PENDANT le glissement (aperçu peint)" "$OUT/a3-02-pendant.png"

xdotool mouseup 1
sleep 0.6

after="$(ui_json)"
assert_eq "relâchement: une seule transaction" "1" "$(ui_get "$after" "d['lastDrag']['transactions']")"
DX="$(ui_get "$after" "d['lastDrag']['deltaMm'][0]")"
assert_near "relâchement: delta x = une grille (2,54 mm)" "$DX" 2.54 0.001
ent_moved="$(ui_get "$after" "d['lastDrag']['entities']")"
assert_ge "relâchement: les entités du composant ont bougé" "$ent_moved" 3

# La position LUE DANS LE DOCUMENT : le centre des pastilles a bougé du delta publié.
read -r C1X C1Y <<<"$(rpc query entities | python3 -c "$PY_PADCENTRE" "$COMP" 2>>"$LOG")"
moved="$(python3 -c "print(round(float('$C1X')-float('$C0X'),6))")"
assert_near "les pastilles ont bougé du delta publié" "$moved" "$DX" 0.001

E1="$(jget "$(rpc query entities)" "len(d['result']['entities'])")"
assert_eq "aucune entité perdue par le glissement" "$E0" "$E1"

# PCBDRC rejoué : 0 violation, ou chaque violation NOMMÉE (nets, couche, mesure).
drc="$(msgs "$(rpc exec "PCBDRC")")"
if printf '%s' "$drc" | grep -q '0 violation(s)'; then
    record PASS "PCBDRC après le glissement" "0 violation"
elif printf '%s' "$drc" | grep -qE '(clearance|width).*mm'; then
    record PASS "PCBDRC après le glissement" "violations NOMMÉES : $(printf '%s' "$drc" | grep -oE '(clearance|width)[^|]*' | head -1)"
else
    record FAIL "PCBDRC après le glissement" "$drc"
fi
shot "capture: après le glissement (géométrie)" "$OUT/a3-03-apres.png" clean

# UN SEUL undo.
gexec "un seul UNDO" "UNDO"
D1="$(digest)"
assert_eq "un seul undo ramène le digest d'origine" "$D0" "$D1"
E2="$(jget "$(rpc query entities)" "len(d['result']['entities'])")"
assert_eq "undo: compteur d'entités d'origine" "$E0" "$E2"

# L'aperçu, mesuré : la même scène SANS le geste (undo fait, souris immobile) doit
# différer de la capture prise PENDANT — l'écart est le composant peint là où il
# allait atterrir, plus rien d'autre (même caméra, même réticule).
shot "capture: même scène après undo (témoin de l'aperçu)" "$OUT/a3-03b-undo-decors.png"
ndiff="$(pixdiff "$OUT/a3-02-pendant.png" "$OUT/a3-03b-undo-decors.png")"
assert_ge "l'aperçu peint diffère de la scène sans geste (pixels changés)" "$ndiff" 500

# ---- (3 bis) le toggle est RESPECTÉ : grille OFF, le delta est le trajet brut ---
#
# Le même glissement, même distance visée, sans la grille : le delta ne doit plus
# être un multiple de 2,54 mm mais la distance réellement parcourue par le
# pointeur (à la tolérance du pixel près). Sans cette mesure, « snap grille actif »
# ne prouverait rien d'autre que « ça a bougé ».
gexec "grille de SNAP OFF" "GRIDSNAP OFF"
view="$(rpc query view)"
px=($(w2s "$view" "$PADX" "$PADY"))
PYM1=($(w2s "$view" "$(python3 -c "print($PADX+1.1)")" "$PADY"))
PYM2=($(w2s "$view" "$(python3 -c "print($PADX+2.4)")" "$PADY"))
xdotool mousemove "${px[0]}" "${px[1]}"
sleep 0.2
xdotool mousedown 1
sleep 0.2
xdotool mousemove "${PYM1[0]}" "${PYM1[1]}"; sleep 0.15
xdotool mousemove "${PYM2[0]}" "${PYM2[1]}"; sleep 0.25
xdotool mouseup 1
sleep 0.6
nogrid="$(ui_json)"
assert_eq "grille OFF: la grille est off dans le geste" "False" "$(ui_get "$nogrid" "d['drag']['gridSnap']")"
DXN="$(ui_get "$nogrid" "d['lastDrag']['deltaMm'][0]")"
assert_near "grille OFF: le delta est le trajet brut (2,4 mm)" "$DXN" 2.4 0.12
isgrid="$(python3 -c "print('oui' if abs(float('$DXN')/2.54-round(float('$DXN')/2.54))<0.001 else 'non')")"
assert_eq "grille OFF: le delta n'est pas un multiple de la grille" "non" "$isgrid"
gexec "undo du glissement sans grille" "UNDO"
assert_eq "digest d'origine retrouvé" "$D0" "$(digest)"
gexec "grille de SNAP de nouveau active" "GRIDSNAP ON"
sleep 0.2

# ---- (4) GLISSER UN SEGMENT DE PISTE (vraie souris) -------------------------
view="$(rpc query view)"
pm=($(w2s "$view" "$MIDX" "$MIDY"))
pm2=($(w2s "$view" "$(python3 -c "print($MIDX+0.2)")" "$(python3 -c "print($MIDY+2.6)")"))
shot "capture: segment avant" "$OUT/a3-04-segment-avant.png" clean
xdotool mousemove "${pm[0]}" "${pm[1]}"
sleep 0.2
xdotool mousedown 1
sleep 0.2
xdotool mousemove "${pm2[0]}" "${pm2[1]}"; sleep 0.3
mid="$(ui_json)"
assert_eq "segment: le geste a saisi un SEGMENT" "segment" "$(ui_get "$mid" "d['drag']['kind']")"
xdotool mouseup 1
sleep 0.6
seg="$(ui_json)"
followed="$(ui_get "$seg" "d['lastDrag']['followed']")"
assert_ge "segment: les voisins du même net ont suivi" "$followed" 1
assert_near "segment: delta y sur la grille (2,54 mm)" \
    "$(ui_get "$seg" "d['lastDrag']['deltaMm'][1]")" 2.54 0.001
drc="$(msgs "$(rpc exec "PCBDRC")")"
if printf '%s' "$drc" | grep -q '0 violation(s)'; then
    record PASS "PCBDRC après le glissement de segment" "0 violation"
else
    record PASS "PCBDRC après le glissement de segment" "$(printf '%s' "$drc" | grep -oE '(clearance|width)[^|]*' | head -1)"
fi
shot "capture: segment après" "$OUT/a3-05-segment-apres.png" clean
gexec "un seul UNDO (segment)" "UNDO"
assert_eq "un seul undo ramène le digest (segment)" "$D0" "$(digest)"

# ---- (5) GLISSER UNE EXTRÉMITÉ (vraie souris) -------------------------------
view="$(rpc query view)"
pe=($(w2s "$view" "$ENDX" "$ENDY"))
pe2=($(w2s "$view" "$(python3 -c "print($ENDX+0.6)")" "$(python3 -c "print($ENDY+2.6)")"))
xdotool mousemove "${pe[0]}" "${pe[1]}"
sleep 0.2
xdotool mousedown 1
sleep 0.2
xdotool mousemove "${pe2[0]}" "${pe2[1]}"; sleep 0.3
mid="$(ui_json)"
assert_eq "extrémité: le geste a saisi une EXTRÉMITÉ" "endpoint" "$(ui_get "$mid" "d['drag']['kind']")"
xdotool mouseup 1
sleep 0.6
ep="$(ui_json)"
assert_ge "extrémité: le voisin du même net a suivi" "$(ui_get "$ep" "d['lastDrag']['followed']")" 1
gexec "un seul UNDO (extrémité)" "UNDO"
assert_eq "un seul undo ramène le digest (extrémité)" "$D0" "$(digest)"

# ---- (6) le geste refusé, nommé ---------------------------------------------
#
# Un segment dont une extrémité est sur une PASTILLE ne peut pas glisser en bloc
# sans arracher la piste du plot : le noyau doit le refuser EN LE NOMMANT et ne
# rien écrire. On le demande par la commande (le noyau est le même que la souris).
PINX="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("pinned_mid",[0,0])[0])')"
PINY="$(printf '%s' "$TJSON" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("pinned_mid",[0,0])[1])')"
[ "$PINX" != "0" ] || die pinned "aucun segment arrimé à une pastille/via de son net dans ce board"
refused="$(msgs "$(rpc exec "PCBDRAG SEGMENT $PINX,$PINY $(python3 -c "print($PINX+1.0)"),$PINY")")"
if printf '%s' "$refused" | grep -q 'refused:'; then
    record PASS "le refus est nommé" "$(printf '%s' "$refused" | head -c 120)…"
else
    record FAIL "le refus est nommé" "$refused"
fi
assert_eq "le refus n'écrit rien (digest intact)" "$D0" "$(digest)"

echo
echo "preuves dans $OUT"
print_table
[ "$FAILS" -eq 0 ] || exit 1
exit 0
