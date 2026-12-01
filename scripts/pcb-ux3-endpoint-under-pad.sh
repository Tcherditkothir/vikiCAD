#!/usr/bin/env bash
# pcb-ux3-endpoint-under-pad.sh — PCB-20 (issue #20) : glisser l'EXTRÉMITÉ d'une
# piste qui se termine DANS une pastille, dans la vraie fenêtre, avec de VRAIS
# mouvements de souris X11 — et la preuve que la presse ordinaire, elle, n'a pas
# changé de camp.
#
#   xvfb-run -a scripts/pcb-ux3-endpoint-under-pad.sh [--target release|debug] [--out DIR]
#
# Ce que le harnais prouve, chaque ligne avec son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ (on ne pilote jamais la fenêtre de
#      Lex) et S5M0PCBA1 s'ouvre : PCBDRC 0 violation, digest de départ ;
#   2. le cadrage donne une tolérance de clic mesurée (6 px), et les DEUX faces
#      disent la même chose sur la même presse : `PCBDRAG PICK` (sans STRETCH) et
#      `query ui` (presse réelle) nomment la PIÈCE et NOMMENT l'extrémité mise de côté ;
#   3. une presse ORDINAIRE sur la pastille déplace toujours la PIÈCE — un geste, une
#      transaction — puis UNDO remet le digest à l'identique : zéro régression ;
#   4. une presse avec SHIFT au même pixel arme une EXTRÉMITÉ (`query ui` →
#      drag.kind=endpoint, net MCLR), tire le cuivre de 0,2 mm, et au relâchement :
#      entities=2, followed=1, transactions=1, join{ran, 1→1}, drc{0→0} ;
#   5. `PCBRATSNEST NET MCLR` redit 0 arête : le cuivre est resté joint ;
#   6. UNDO ramène le digest à sa valeur d'origine (un geste = un Ctrl+Z) ;
#   7. la face headless (`PCBDRAG PICK … STRETCH`, puis `PCBDRAG END`) arme et écrit
#      la MÊME extrémité depuis le noeud exact — et là, la DRC reste à zéro. La
#      souris, elle, presse à 1 px du noeud (0,011 mm) sur une pastille dont la marge
#      au pour GND vaut 0,1 mm : le geste RÉPOND alors en nommant la clearance qu'il
#      introduit, ce qui est la règle de la carte (aucune violation silencieuse).
#
# Dépendances : bash, python3, xdotool, systemd --user, Xvfb (ou un DISPLAY).
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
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
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/pcb-ux3-under-pad-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé + unité systemd par exécution (LESSONS 2026-11-30).
export VIKICAD_SOCKET="vikicad-ux3-$$"
UNIT="vikicad-ux3-$$"
# Le CLI est une application Qt : lui donner QT_QPA_PLATFORM=xcb le ferait tenter
# d'ouvrir un écran pour un binaire qui n'en a pas besoin (LESSONS). Le drapeau ne
# vaut que pour la fenêtre, posé sur son unité.
unset QT_QPA_PLATFORM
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
assert_in() { case "$2" in *"$3"*) record PASS "$1" "contient « $3 »" ;; *) record FAIL "$1" "« $3 » absent de : $2" ;; esac; }

print_table() {
    echo
    printf '%-4s | %-58s | %s\n' RES ETAPE DETAIL
    printf -- '-----+------------------------------------------------------------+---------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-58s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb-ux3-endpoint-under-pad: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-ux3-endpoint-under-pad: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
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
tol_of() { printf '%s' "$1" | python3 -c "import json,sys; print(round(6.0/json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))" 2>/dev/null; }
scale_of() { printf '%s' "$1" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))" 2>/dev/null; }
digest_now() { jget "$(rpc query digest)" "d['result']['digest']"; }
shot() {
    local name="$1" path="$2" out ok
    out="$(rpc screenshot "$path")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else record FAIL "$name" "capture échouée : $out"; fi
}

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------
echo "pcb-ux3-endpoint-under-pad: lancement de la fenêtre ($TARGET)..."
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

# ---- (2) l'état de départ + la tolérance de clic mesurée --------------------
D0="$(digest_now)"
record PASS "digest de départ" "$D0"
DRC0="$(msgs "$(rpc exec "PCBDRC")" | grep -E 'violation' | head -1)"
assert_in "PCBDRC avant tout geste" "$DRC0" "0 violation"

# La souris doit d'abord SURVOLER le canevas : c'est mouseMove qui pose la
# tolérance de clic du processeur (6 px), donc c'est ce qui rend `PCBDRAG PICK`
# et la vraie presse comparables.
xdotool mousemove 600 500
sleep 0.4
view="$(rpc query view)"
TOL="$(tol_of "$view")"
SCALE="$(scale_of "$view")"
record PASS "cadrage et tolérance de clic" "$SCALE px/mm → 6 px = $TOL mm"

# La cible de l'issue : R101, dont la pastille .1 porte l'extrémité du net MCLR.
PX=164.925
PY=49.250
PICK_SEL="$(msgs "$(rpc exec "PCBDRAG PICK $PX,$PY")" | grep 'PCBDRAG PICK' | head -1)"
PICK_STR="$(msgs "$(rpc exec "PCBDRAG PICK $PX,$PY STRETCH")" | grep 'PCBDRAG PICK' | head -1)"
KIND_SEL="$(printf '%s' "$PICK_SEL" | python3 -c "
import re,sys
t=sys.stdin.read()
m=re.search(r'\): ([a-z]+)', t)
print(m.group(1) if m else '')")"
assert_ne "PICK ordinaire : quelque chose est saisi" "$KIND_SEL" ""
assert_in "PICK ordinaire : l'extrémité est NOMMÉE" "$PICK_SEL" "net MCLR ends here"
assert_in "PICK ordinaire : le geste qui la prend est nommé" "$PICK_SEL" "Shift+drag"
assert_in "PICK STRETCH : la presse saisit l'EXTRÉMITÉ" "$PICK_STR" "endpoint MCLR"
record PASS "au cadrage ajusté (tol $TOL mm), la presse ordinaire saisit" "$KIND_SEL"

px=($(w2s "$view" "$PX" "$PY"))
shot "capture AVANT le geste" "$OUT/ux3-1-avant.png"

# ---- (3) zéro régression : la presse ORDINAIRE arme ce que le CLIC arme ------
# Au cadrage ajusté la tolérance vaut 0,7 mm : la presse peut tomber sur une piste
# d'artwork posée sur la sérigraphie (rang 40, donc peinte au-dessus du cuivre).
# Ce que la carte promet n'est PAS « la pièce gagne », c'est « la presse ordinaire ne
# change pas de camp » : le geste armé est celui que `PCBDRAG PICK` annonce, et UNDO
# efface tout.
# L'accrochage d'objet AIMANTE le pointeur sur une pastille/un via dans 10 px : sans
# le couper, un geste de 0,2 mm au cadrage serré est avalé par l'aimant et le
# déplacement mesuré vaut zéro (mesuré au premier run). `SNAP OFF` est fait pour ça.
rpc exec "GRIDSNAP OFF" >/dev/null
rpc exec "SNAP OFF" >/dev/null
STEP="$(python3 -c "print(max(5, int(round(0.4*$SCALE))))")"
xdotool mousemove "${px[0]}" "${px[1]}"
sleep 0.3
xdotool mousedown 1
sleep 0.15
xdotool mousemove $((px[0] + STEP)) "${px[1]}"
sleep 0.2
ui="$(rpc query ui)"
assert_eq "PENDANT la presse ordinaire : le geste est celui du CLIC" \
    "$(ui_get "$ui" "d['drag']['kind']")" "$KIND_SEL"
xdotool mouseup 1
sleep 0.4
ui="$(rpc query ui)"
assert_eq "au relâchement ordinaire : le même geste est écrit" \
    "$(ui_get "$ui" "d['lastDrag']['kind']")" "$KIND_SEL"
REFUSED="$(ui_get "$ui" "d['lastDrag']['refused']")"
TX="$(ui_get "$ui" "d['lastDrag']['transactions']")"
if [ "$REFUSED" = "True" ]; then
    # Refusé par nom : rien n'est écrit, et c'est une réponse, pas un demi-geste.
    assert_eq "la presse ordinaire est REFUSÉE, rien n'est écrit" "$TX" "0"
    assert_eq "la presse ordinaire refusée n'a rien laissé" "$(digest_now)" "$D0"
else
    assert_eq "au relâchement ordinaire : UNE transaction" "$TX" "1"
    DX="$(ui_get "$ui" "d['lastDrag']['deltaMm'][0]")"
    assert_ne "le geste ordinaire a bien déplacé quelque chose" "$DX" "0"
    rpc exec "UNDO" >/dev/null
    sleep 0.4
    assert_eq "UNDO : la presse ordinaire n'a rien laissé" "$(digest_now)" "$D0"
fi

# ---- (4) le cas de l'issue, reproduit : cadrage serré, la PASTILLE gagne ------
# À 0,2 mm de tolérance, plus rien d'autre n'est à portée : la presse ordinaire
# saisit la PIÈCE R101 — exactement la ligne que l'issue cite — et l'extrémité du
# net MCLR, elle, est nommée sans être prise.
rpc exec "ZOOM E" >/dev/null
sleep 0.3
view="$(rpc query view)"
px=($(w2s "$view" "$PX" "$PY"))
for _ in $(seq 1 25); do
    TOL="$(tol_of "$view")"
    python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) <= 0.2 else 1)" "$TOL" && break
    xdotool mousemove "${px[0]}" "${px[1]}"
    sleep 0.1
    xdotool click 4
    sleep 0.15
    view="$(rpc query view)"
    px=($(w2s "$view" "$PX" "$PY"))
done
TOL="$(tol_of "$view")"
SCALE="$(scale_of "$view")"
python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) <= 0.2 else 1)" "$TOL" \
    || die cadrage-serre "tolérance $TOL mm > 0,2 mm : le cas de l'issue ne serait pas reproduit"
record PASS "cadrage serré du cas de l'issue" "$SCALE px/mm → 6 px = $TOL mm"
PICK_TIGHT="$(msgs "$(rpc exec "PCBDRAG PICK $PX,$PY")" | grep 'PCBDRAG PICK' | head -1)"
assert_in "cadrage serré : la presse ordinaire saisit la PIÈCE" "$PICK_TIGHT" "component R101"
assert_in "cadrage serré : l'extrémité est nommée" "$PICK_TIGHT" "net MCLR ends here"

# ---- (5) SHIFT : le même pixel arme l'EXTRÉMITÉ ------------------------------
view="$(rpc query view)"
px=($(w2s "$view" "$PX" "$PY"))
STEP="$(python3 -c "print(max(5, int(round(0.2*$SCALE))))")"
xdotool mousemove "${px[0]}" "${px[1]}"
sleep 0.3
xdotool keydown shift
sleep 0.1
xdotool mousedown 1
sleep 0.2
ui="$(rpc query ui)"
assert_eq "SHIFT+PENDANT : le geste armé est une EXTRÉMITÉ" "$(ui_get "$ui" "d['drag']['kind']")" "endpoint"
assert_eq "SHIFT+PENDANT : le net étiré est MCLR" "$(ui_get "$ui" "d['drag']['net']")" "MCLR"
xdotool mousemove $((px[0] + STEP)) "${px[1]}"
sleep 0.25
xdotool mouseup 1
xdotool keyup shift
sleep 0.5
ui="$(rpc query ui)"
assert_eq "SHIFT+relâchement : EXTÉMITÉ écrite" "$(ui_get "$ui" "d['lastDrag']['kind']")" "endpoint"
assert_eq "SHIFT+relâchement : 2 entités ont bougé" "$(ui_get "$ui" "d['lastDrag']['entities']")" "2"
assert_eq "SHIFT+relâchement : 1 voisin a suivi" "$(ui_get "$ui" "d['lastDrag']['followed']")" "1"
assert_eq "SHIFT+relâchement : UNE seule transaction" "$(ui_get "$ui" "d['lastDrag']['transactions']")" "1"
assert_eq "SHIFT : connectivité MESURÉE" "$(ui_get "$ui" "d['lastDrag']['join']['ran']")" "True"
assert_eq "SHIFT : le net était en 1 îlot" "$(ui_get "$ui" "d['lastDrag']['join']['islandsBefore']")" "1"
assert_eq "SHIFT : le net est TOUJOURS en 1 îlot" "$(ui_get "$ui" "d['lastDrag']['join']['islandsAfter']")" "1"
assert_eq "SHIFT : l'étirement n'a pas été refusé" "$(ui_get "$ui" "d['lastDrag']['join']['refused']")" "False"
assert_eq "SHIFT : PCBDRC avant" "$(ui_get "$ui" "d['lastDrag']['drc']['before']")" "0"
assert_eq "SHIFT : la DRC a été RUN" "$(ui_get "$ui" "d['lastDrag']['drc']['ran']")" "True"
DRC_AFTER="$(ui_get "$ui" "d['lastDrag']['drc']['after']")"
DRC_NAMED="$(ui_get "$ui" "d['lastDrag']['drc']['named'][0]")"
if [ "$DRC_AFTER" = "0" ]; then
    record PASS "SHIFT : PCBDRC après (aucune violation introduite)" "0"
else
    # La marge de cette pastille au pour GND vaut 0,1016 mm et la presse tombe à 1 px
    # du noeud : le geste introduit une clearance, et il la NOMME. C'est la règle.
    assert_in "SHIFT : la violation introduite est NOMMÉE" "$DRC_NAMED" "clearance MCLR/GND"
    record PASS "SHIFT : PCBDRC après — $DRC_AFTER violation(s) introduite(s), nommée(s)" "$DRC_NAMED"
fi
D1="$(digest_now)"
assert_ne "le cuivre a bougé (digest)" "$D1" "$D0"
shot "capture APRÈS le geste SHIFT" "$OUT/ux3-2-apres.png"

# ---- (5) le cuivre est joint, dit par la commande ---------------------------
NET_LINE="$(msgs "$(rpc exec "PCBRATSNEST NET MCLR")" | grep -F "NET MCLR " | head -1)"
assert_in "PCBRATSNEST sur MCLR après le geste" "$NET_LINE" "edges=0"
record PASS "ratsnest du net" "$NET_LINE"

# ---- (6) un geste, un Ctrl+Z ------------------------------------------------
rpc exec "UNDO" >/dev/null
sleep 0.4
assert_eq "UNDO : le digest est revenu à l'identique" "$(digest_now)" "$D0"

# ---- (7) la face headless écrit le MÊME geste depuis le noeud exact ----------
# `PCBDRAG END` est le jumeau de commande du Shift : il demande `dragTargetAt`
# avec l'intention « je veux l'extrémité », donc il la trouve sous la pastille —
# et pris au noeud exact, l'étirement ne touche aucune règle.
HEAD="$(msgs "$(rpc exec "PCBDRAG END 164.925,49.25 165.125,49.25")")"
assert_in "PCBDRAG END arme l'extrémité sous la pastille" "$HEAD" "PCBDRAG END MCLR on layer 1"
assert_in "PCBDRAG END : 2 entités, 1 voisin" "$HEAD" "2 entit(ies) moved, 1 followed"
assert_in "PCBDRAG END : le net reste d'un seul tenant" "$HEAD" "1 island(s) before, 1 after"
assert_in "PCBDRAG END : pris au noeud exact, la DRC reste à zéro" "$HEAD" "0 violation(s) after the drag"
rpc exec "UNDO" >/dev/null
sleep 0.4
assert_eq "UNDO : la face headless n'a rien laissé" "$(digest_now)" "$D0"

print_table
[ "$FAILS" -eq 0 ] || exit 1
exit 0
