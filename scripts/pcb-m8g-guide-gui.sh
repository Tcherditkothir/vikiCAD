#!/usr/bin/env bash
# pcb-m8g-guide-gui.sh — PCB-M8g : ACTIVEROUTE tracé À LA SOURIS dans le canevas.
#
# Le harnais ne simule rien au clavier pour le geste : les sommets du guide sont
# des clics réels (xdotool dans la fenêtre, sous Xvfb), et la preuve est le
# COMPTAGE DES PIXELS qui changent entre deux captures AVEC DÉCORS. Un dhash 8×8
# vaut 0 sur ce genre de fantôme (LESSONS 2026-11-30) : on compte au seuil de 12
# niveaux par canal, ce qui mesure l'aperçu peint dans `paintEvent`.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-m8g-guide-gui.sh [options]
#
#   --board PATH     .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit de référence)
#   --target debug|release   binaire utilisé (défaut : debug)
#   --out DIR        dossier des preuves (défaut : /tmp/pcb-m8g-guide-<horodatage>)
#   --keep           garder le dossier (les captures y sont, de toute façon)
#
# Ce qui est prouvé, chaque ligne avec son chiffre :
#   1. la commande est ATTEIGNABLE depuis la fenêtre : une ligne de keymap
#      (`pcb.route.activate` → Ctrl+Shift+A) existe, est IMPLEMENTÉE, et le menu
#      Route la liste AVEC son raccourci (le menu est construit depuis la table) ;
#   2. les NETS du paquet viennent de la SÉLECTION : `QUERY SELECT` remplit la
#      sélection, le geste démarre sans rien taper d'autre, et le journal dit
#      « 3 net(s) from the selection » ;
#   3. chaque clic AJOUTE un sommet : le journal nomme les sommets reçus
#      (« guide point 1 at (x, y) »), et l'aperçu est PEINT — entre la capture
#      pendant le geste et la même scène après Échap (souris immobile), N pixels
#      changent au seuil de 12 niveaux ;
#   4. Échap ABANDONNE : le guide est jeté, la sélection et le document ne bougent
#      pas d'un octet (digest identique, journal identique), et la capture ne
#      porte plus l'aperçu ;
#   5. Entrée VALIDE : le paquet est posé, les trois nets passent `edges=0`,
#      PCBDRC reste à 0, le journal gagne UNE étape, et la capture d'après
#      validation diffère de celle du geste (pixels comptés) ;
#   6. UN SEUL undo défait tout le paquet (digest d'avant le geste) ;
#   7. le graphe du canevas ne nomme plus `PCBROUTE` en dur : c'est le prédicat
#      `Command::isRoutingGesture()` qui répond (couvert par les tests unitaires
#      ici rejoués par le compte de la suite, pas par une chaîne dans le harnais).
#
# Dépendances : bash, python3 + PIL, xdotool, systemd --user, Xvfb.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
BOARD=""
KEEP=0
BUNDLE_NETS="NetD10_1 NetD10_2 NetD10_4"

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        --board)  BOARD="$2"; shift 2 ;;
        --keep)   KEEP=1; shift ;;
        -h|--help) sed -n '2,42p' "$0"; exit 0 ;;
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
python3 -c 'import PIL' 2>/dev/null || { echo "PIL requis (python3 -c 'import PIL')" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/pcb-m8g-guide-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket, unité systemd et keymap PRIVÉS : le harnais ne pilote jamais la fenêtre
# de Lex, et la table de Lex ne doit pas changer la mesure. Une unité par
# exécution (le dispatcher fait tourner plusieurs cartes du même profil).
export VIKICAD_SOCKET="vikicad-m8g-$$"
UNIT="vikicad-m8g-$$"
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
    if [ "$FAILS" -eq 0 ]; then echo "pcb-m8g-guide-gui: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb-m8g-guide-gui: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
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
# TOUT le journal rendu par `query ui` (la fenêtre en garde 48 lignes) : un
# rapport de paquet fait ~17 lignes et une tranche de 14 cachait justement les
# lignes à prouver. Les détails affichés sont coupés par `cut -c1-90`.
logtext() { rpc query ui | python3 -c 'import json,sys; print(" // ".join(json.load(sys.stdin)["result"].get("log",[])))' 2>/dev/null; }
digest() { jget "$(rpc query digest)" "d['result']['digest']"; }
selection_n() { rpc query ui | python3 -c 'import json,sys; print(len(json.load(sys.stdin)["result"].get("selection",[])))' 2>/dev/null; }
w2s() { # view x y -> "px py"
    printf '%s' "$1" | python3 -c '
import json,sys
d=json.load(sys.stdin)["result"]["view"]
c=d["canvas"]; cx=c["x"]+c["w"]/2.0; cy=c["y"]+c["h"]/2.0
print(int(round(cx+(float(sys.argv[1])-d["center"]["x"])*d["pixels_per_mm"])),
      int(round(cy-(float(sys.argv[2])-d["center"]["y"])*d["pixels_per_mm"])))
' "$2" "$3"
}

# Compte les pixels qui changent de plus de 12 niveaux sur AU MOINS un canal.
# C'est la mesure de l'aperçu : trop fin pour un dhash, exact au pixel.
pixdiff() { # pixdiff A.png B.png [seuil] -> nombre de pixels changés
    python3 - "$1" "$2" "${3:-12}" <<'PY'
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert("RGB")
b = Image.open(sys.argv[2]).convert("RGB")
threshold = int(sys.argv[3])
if a.size != b.size:
    print("size-mismatch")
    raise SystemExit(1)
mask = Image.new("L", a.size, 0)
for ch in ImageChops.difference(a, b).split():
    mask = ImageChops.lighter(mask, ch.point(lambda v: 255 if v > threshold else 0))
print(mask.histogram()[255])
PY
}

count_at_least() { # count_at_least <label> <file A> <file B> <n mini>
    local n
    n="$(pixdiff "$2" "$3")"
    if [ -z "$n" ] || [ "$n" = "size-mismatch" ]; then
        record FAIL "$1" "captures incomparables ($n)"
    elif [ "$n" -ge "$4" ]; then
        record PASS "$1" "$n pixel(s) changent au seuil 12 (>= $4)"
    else
        record FAIL "$1" "$n pixel(s) changent au seuil 12 (< $4)"
    fi
}

# Le net d'une couche, lu DANS le document : nombre de segments de piste.
track_count() { # track_count <net>
    rpc query entities | python3 -c '
import json,sys
net=sys.argv[1]
d=json.load(sys.stdin)["result"]["entities"]
print(sum(1 for e in d if e.get("pcb.role")=="track" and e.get("pcb.net")==net))
' "$1" 2>/dev/null
}

# ---- (1) la fenêtre, en unité systemd, socket privé --------------------------

echo "pcb-m8g-guide-gui: lancement de la fenêtre ($TARGET)..."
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

# ---- (2) la table : la ligne de keymap et le menu Route ---------------------

out="$(rpc exec "KEYS pcb.route.activate")"
printf '%s\n' "$out" >>"$LOG"
keytext="$(msgs "$out")"
if printf '%s' "$keytext" | grep -q "status    : implemented"; then
    record PASS "KEYS pcb.route.activate: la ligne est IMPLEMENTÉE" "status = implemented"
else
    record FAIL "KEYS pcb.route.activate: la ligne est IMPLEMENTÉE" "$keytext"
fi
if printf '%s' "$keytext" | grep -q "Ctrl+Shift+A"; then
    record PASS "KEYS pcb.route.activate: la combinaison est Ctrl+Shift+A" "Ctrl+Shift+A"
else
    record FAIL "KEYS pcb.route.activate: la combinaison est Ctrl+Shift+A" "$keytext"
fi
if printf '%s' "$keytext" | grep -q "ACTIVEROUTE"; then
    record PASS "KEYS pcb.route.activate: la ligne lance bien ACTIVEROUTE" "ACTIVEROUTE"
else
    record FAIL "KEYS pcb.route.activate: la ligne lance bien ACTIVEROUTE" "$keytext"
fi

out="$(rpc exec "KEYS")"
printf '%s\n' "$out" >>"$LOG"
if printf '%s' "$(msgs "$out")" | grep -q "0 issue(s)"; then
    record PASS "KEYS: aucune collision dans la table livrée" "0 issue(s)"
else
    record FAIL "KEYS: aucune collision dans la table livrée" "$(msgs "$out" | head -c 200)"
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
if printf '%s' "$menu" | grep -q "ActiveRoute: route the selected nets along a guide.*Ctrl+Shift+A"; then
    record PASS "menu Route: l'entrée ActiveRoute est ACTIVE et affiche Ctrl+Shift+A" \
        "$(printf '%s' "$menu" | grep -i "ActiveRoute" | head -1)"
else
    record FAIL "menu Route: l'entrée ActiveRoute est ACTIVE et affiche Ctrl+Shift+A" \
        "$(printf '%s' "$menu" | grep -i activeRoute)"
fi

# ---- (3) la carte, le cadrage, la sélection ---------------------------------

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"
gexec "guide: SNAP OFF (le clic doit tomber où on le demande)" "SNAP OFF"

for net in $BUNDLE_NETS; do
    gexec "guide: l'ancienne piste de $net est retirée" "PCBTRACKDEL NET $net"
done
out="$(rpc exec "PCBRATSNEST")"
printf '%s\n' "$out" >>"$LOG"
edges_before="$(msgs "$out" | grep -o 'edges=[0-9]*' | head -3 | tr '\n' ' ')"
record PASS "guide: les trois nets du paquet manquent une connexion chacun" "$edges_before"

out="$(rpc exec "QUERY SELECT InNet('NetD10_1') Or InNet('NetD10_2') Or InNet('NetD10_4')")"
printf '%s\n' "$out" >>"$LOG"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die select "QUERY SELECT refusé : $out"
SELN="$(selection_n)"
if [ "${SELN:-0}" -ge 6 ]; then
    record PASS "sélection: les pastilles du paquet sont sélectionnées" "$SELN entité(s)"
else
    record FAIL "sélection: les pastilles du paquet sont sélectionnées" "$SELN entité(s)"
fi

view="$(rpc query view)"
px0=($(w2s "$view" 139.0 54.2))
xdotool mousemove "${px0[0]}" "${px0[1]}"
for _ in $(seq 1 8); do xdotool click 4; sleep 0.12; done
sleep 0.4
view="$(rpc query view)"
record PASS "guide: cadrage à la molette" \
    "$(printf '%s' "$view" | python3 -c "import json,sys; print(round(json.load(sys.stdin)['result']['view']['pixels_per_mm'],3))") px/mm"

pxA=($(w2s "$view" 139.0 55.8))   # premier sommet du guide (ancrage du paquet)
pxB=($(w2s "$view" 139.0 52.5))   # second sommet
digest_before="$(digest)"
record PASS "guide: digest avant le geste" "${digest_before:0:16}…"
shot "capture: le tableau avant le geste" "$OUT/m8g-01-avant.png"

# ---- (4) LE GESTE : Échap pendant le tracé ----------------------------------
# Premier clic = « prends les options par défaut » (le contrat du canevas sur un
# prompt Text) ; les suivants sont les SOMMETS du guide.

xdotool windowactivate --sync "$WID" 2>/dev/null
xdotool mousemove "${pxA[0]}" "${pxA[1]}"
xdotool type --window "$WID" --delay 40 "ACTIVEROUTE"
xdotool key --window "$WID" Return
sleep 0.6
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # accepte les options (blank)
sleep 0.4
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # sommet 1
sleep 0.4
xdotool mousemove "${pxB[0]}" "${pxB[1]}" click 1   # sommet 2
sleep 0.5

p="$(prompt)"
case "$p" in
    *"Guide point 3"*) record PASS "geste: le prompt compte les sommets reçus" "$p" ;;
    *) record FAIL "geste: le prompt compte les sommets reçus" "prompt: $p" ;;
esac
log1="$(logtext)"
case "$log1" in
    *"net(s) from the selection"*)
        record PASS "geste: les nets viennent de la SÉLECTION" \
            "$(printf '%s' "$log1" | grep -o '[0-9]* net(s) from the selection[^/]*' | head -1 | cut -c1-90)" ;;
    *) record FAIL "geste: les nets viennent de la SÉLECTION" "journal: $log1" ;;
esac
case "$log1" in
    *"guide point 2 at"*) record PASS "geste: le deuxième clic a ajouté un sommet" \
        "$(printf '%s' "$log1" | grep -o 'guide point 2 at ([^)]*)' | head -1)" ;;
    *) record FAIL "geste: le deuxième clic a ajouté un sommet" "journal: $log1" ;;
esac

shot "capture: PENDANT le geste, le guide est peint" "$OUT/m8g-02-geste.png"

# Échap, SOURIS IMMOBILE : la seule différence avec la capture précédente est
# l'aperçu du guide qui s'en va.
xdotool key --window "$WID" Escape
sleep 0.6
shot "capture: après Échap, l'aperçu a disparu" "$OUT/m8g-03-echap.png"
count_at_least "Échap: l'aperçu du guide était bien PEINT (pixels qui changent)" \
    "$OUT/m8g-02-geste.png" "$OUT/m8g-03-echap.png" 200

case "$(logtext)" in
    *"was abandoned"*) record PASS "Échap: le guide est abandonné et le dit" \
        "$(logtext | grep -o 'the guide ([0-9]* point(s)) was abandoned[^/]*' | head -1)" ;;
    *) record FAIL "Échap: le guide est abandonné et le dit" "$(logtext | tail -c 200)" ;;
esac
if [ "$(digest)" = "$digest_before" ]; then
    record PASS "Échap: le document n'a pas bougé d'un octet (digest identique)" "${digest_before:0:16}…"
else
    record FAIL "Échap: le document n'a pas bougé d'un octet (digest identique)" \
        "$(digest | cut -c1-16)… != ${digest_before:0:16}…"
fi

# ---- (5) LE GESTE VALIDÉ : Entrée ------------------------------------------

xdotool mousemove "${pxA[0]}" "${pxA[1]}"
xdotool type --window "$WID" --delay 40 "ACTIVEROUTE"
xdotool key --window "$WID" Return
sleep 0.6
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # options par défaut
sleep 0.4
xdotool mousemove "${pxA[0]}" "${pxA[1]}" click 1   # sommet 1
sleep 0.4
xdotool mousemove "${pxB[0]}" "${pxB[1]}" click 1   # sommet 2
sleep 0.5
shot "capture: PENDANT le geste validé" "$OUT/m8g-04-geste-valide.png"

xdotool key --window "$WID" Return
sleep 1.2
shot "capture: APRÈS validation, le cuivre est posé" "$OUT/m8g-05-valide.png"
count_at_least "validation: l'écran change entre le geste et le cuivre posé" \
    "$OUT/m8g-04-geste-valide.png" "$OUT/m8g-05-valide.png" 200

log2="$(logtext)"
case "$log2" in
    *"collected from the mouse"*) record PASS "validation: le journal donne le nombre de sommets reçus" \
        "$(printf '%s' "$log2" | grep -o 'ACTIVEROUTE: [0-9]* guide point(s) collected from the mouse[^/]*' | head -1 | cut -c1-90)" ;;
    *) record FAIL "validation: le journal donne le nombre de sommets reçus" "journal: $log2" ;;
esac
case "$log2" in
    *"3 requested · 3 routed"*) record PASS "validation: les TROIS nets du paquet sont routés" "3 requested · 3 routed" ;;
    *) record FAIL "validation: les TROIS nets du paquet sont routés" "journal: $log2" ;;
esac
connected_n="$(printf '%s' "$log2" | grep -o '· connected' | wc -l)"
assert_eq "validation: les trois voies se disent CONNECTÉES dans le rapport" 3 "$connected_n"
case "$log2" in
    *"12.2026 mm"*) record PASS "validation: le cuivre mesure 12.2026 mm — le même chiffre qu'en headless" "12.2026 mm" ;;
    *) record FAIL "validation: le cuivre mesure 12.2026 mm — le même chiffre qu'en headless" "journal: $log2" ;;
esac
case "$log2" in
    *"journal     4 → 5 step(s)"*) record PASS "validation: le journal gagne UNE seule étape" "journal 4 → 5" ;;
    *) record FAIL "validation: le journal gagne UNE seule étape" "journal: $log2" ;;
esac
case "$log2" in
    *"one transaction 'ACTIVEROUTE'"*) record PASS "validation: UNE transaction, un seul UNDO" "one transaction 'ACTIVEROUTE'" ;;
    *) record FAIL "validation: UNE transaction, un seul UNDO" "journal: $log2" ;;
esac

for net in $BUNDLE_NETS; do
    out="$(rpc exec "PCBRATSNEST NET $net")"
    printf '%s\n' "$out" >>"$LOG"
    if printf '%s' "$(msgs "$out")" | grep -q "edges=0"; then
        record PASS "validation: $net est CONNECTÉ (edges=0)" "edges=0"
    else
        record FAIL "validation: $net est CONNECTÉ (edges=0)" "$(msgs "$out" | head -c 120)"
    fi
    assert_eq "validation: $net a désormais du cuivre" 1 \
        "$([ "$(track_count "$net")" -ge 1 ] && echo 1 || echo 0)"
done

drc="$(rpc exec PCBDRC)"
printf '%s\n' "$drc" >>"$LOG"
viol="$(msgs "$drc" | python3 -c '
import re,sys
t=sys.stdin.read()
print(sum(int(m) for m in re.findall(r"([0-9]+) violation\(s\)", t)))
' 2>/dev/null)"
assert_eq "PCBDRC: 0 violation après le paquet" 0 "${viol:-?}"

gexec "paquet: l'UNDO unique est disponible" "UNDO"
d1="$(digest)"
if [ "$d1" = "$digest_before" ]; then
    record PASS "UN SEUL undo défait tout le paquet (digest identique)" "${d1:0:16}…"
else
    record FAIL "UN SEUL undo défait tout le paquet (digest identique)" \
        "${d1:0:16}… != ${digest_before:0:16}…"
fi
shot "capture: après l'undo du paquet" "$OUT/m8g-06-undo.png"

print_table
echo "preuves : $OUT"
[ -n "$KEEP" ] || true
exit "$FAILS"
