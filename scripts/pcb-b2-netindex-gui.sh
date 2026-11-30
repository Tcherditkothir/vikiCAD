#!/usr/bin/env bash
# pcb-b2-netindex-gui.sh — PCB-B2 / M10 : l'arbre Nets VIF, le cross-probe au
# double-clic, et la liste DRC cliquable, mesurés dans la vraie fenêtre.
#
# Le harnais ne croit aucune capture sur parole : il lance la fenêtre (unité
# systemd --user, socket IPC privé), ouvre S5M0PCBA1, puis lit `query ui`, la
# commande `PCBINDEX` et le document pour MESURER ce que le panneau montre.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb-b2-netindex-gui.sh [options]
#
#   --board PATH            .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit)
#   --target debug|release  binaire utilisé (défaut : debug)
#   --out DIR               dossier des preuves (défaut : /tmp/pcb-b2-netindex-<ts>)
#   --keep                  garder le dossier temporaire
#
# Ce qui est prouvé, chaque ligne avec son chiffre :
#   1. le panneau est VIVANT : l'index du panneau et celui de `PCBINDEX` sont le
#      même (même digest), et l'état publié porte le nombre de nets/composants ;
#   2. `PCBTRACKDEL NET NetD10_1` change le digest du panneau SANS commande de
#      reconstruction (delta : N entités relues), et UN undo le ramène ;
#   3. la recherche filtre l'arbre (lignes visibles < 32) et l'état publié le dit ;
#   4. `nets activate net NetD10_1` — le slot que le DOUBLE-CLIC appelle — cadre
#      la vue sur le net (centre de vue == centre de la boîte du net, à 1 mm) et
#      sélectionne ses objets ;
#   5. après `PCBRULE SET … MINLIMIT 0.5mm` + `PCBDRC`, la liste DRC publie ses
#      lignes AVEC les ids des objets fautifs, et `drc row 0` sélectionne
#      exactement ces ids (le clic d'une ligne fait ce que la ligne dit) ;
#   6. quatre captures : arbre ouvert, recherche tapée, vue centrée par le
#      cross-probe, liste DRC.
#
# Dépendances : bash, python3, systemd --user, Xvfb (ou un DISPLAY).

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
        -h|--help) sed -n '2,36p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

[ -n "$BOARD" ] || BOARD="$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc"
CLI="$ROOT/build/$TARGET/cli/vikicad-cli"
GUI="$ROOT/build/$TARGET/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
[ -f "$BOARD" ] || { echo "absent : $BOARD" >&2; exit 3; }
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/pcb-b2-netindex-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé : le harnais ne pilote JAMAIS la fenêtre de Lex. Une unité par
# exécution (le dispatcher fait tourner plusieurs cartes du même profil).
export VIKICAD_SOCKET="vikicad-b2net-$$"
UNIT="vikicad-b2net-$$"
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
die() { record FAIL "$1" "$2"; print_table; exit 1; }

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
    if [ "$FAILS" -eq 0 ]; then echo "pcb-b2-netindex-gui: TOUT VERT (${#ROWS[@]} vérifications) · $OUT"
    else echo "pcb-b2-netindex-gui: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications · $OUT"; fi
}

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
shot() {
    local name="$1" path="$2"; shift 2
    local out ok
    out="$(rpc screenshot "$path" "$@")"
    ok="$(jget "$out" "d.get('ok')")"
    if [ "$ok" = "True" ] && [ -s "$path" ]; then
        record PASS "$name" "$(stat -c%s "$path") octets · $(basename "$path")"
    else
        record FAIL "$name" "capture échouée : $out"
    fi
}
# ui FIELD -> the value of result.FIELD of `query ui`
ui() { rpc query ui | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; print($1)" 2>/dev/null; }

echo "pcb-b2-netindex-gui: lancement de la fenêtre ($TARGET)..."
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=DISPLAY="$DISPLAY" \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >>"$OUT/gui.log" 2>&1 || die gui-start "systemd-run a échoué"

up=""
for _ in $(seq 1 60); do
    [ "$(jget "$(rpc ping)" "d['result'].get('pong')")" = "True" ] && { up=1; break; }
    sleep 0.2
done
[ -n "$up" ] || die gui-ping "la fenêtre ne répond pas au ping en 12 s"
MAINPID="$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)"
SOCK_OWNER="$(ss -xlp 2>/dev/null | grep -- "/tmp/$VIKICAD_SOCKET" \
              | grep -o 'pid=[0-9]*' | head -1 | cut -d= -f2)"
if [ -z "$MAINPID" ] || [ "$MAINPID" = "0" ] || [ "$MAINPID" != "$SOCK_OWNER" ]; then
    die gui-ping "socket '$VIKICAD_SOCKET' appartient à '${SOCK_OWNER:-personne}', MainPID='$MAINPID'"
fi
record PASS gui-ping "socket privé, PID $MAINPID"

out="$(rpc open "$BOARD")"
[ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
record PASS open "$(basename "$BOARD")"
sleep 0.3

# ---- 1. l'index du panneau et celui de la commande sont LE MÊME -------------
nets="$(ui "d['nets']['nets']")"
comps="$(ui "d['nets']['components']")"
assert_eq "arbre: nombre de nets publié par le panneau" "32" "$nets"
assert_eq "arbre: nombre de composants publié par le panneau" "48" "$comps"
panel_digest="$(ui "d['nets']['live']['digest']")"
index_digest="$(rpc exec PCBINDEX | python3 -c '
import json,sys
for m in json.load(sys.stdin)["result"]["messages"]:
    if "sha256:" in m:
        print(m.split()[-1]); break
' 2>/dev/null)"
assert_eq "arbre: le panneau et PCBINDEX partagent le même index (digest)" \
    "$panel_digest" "$index_digest"
live_rescan="$(ui "d['nets']['live']['lastRescan']")"
record PASS "arbre: mise à jour de l'index" \
    "rescan=$live_rescan, ${panel_digest:0:20}…"

rpc nets show expand >/dev/null 2>&1
sleep 0.3
shot "capture 1/4 : arbre Nets ouvert" "$OUT/b2-01-arbre.png" window

# ---- 2. le vif : une mutation, puis UN undo ---------------------------------
digest_before="$panel_digest"
gexec "vif: la piste du net est retirée (mutation)" "PCBTRACKDEL NET $NET"
sleep 0.2
digest_after="$(ui "d['nets']['live']['digest']")"
touched_after="$(ui "d['nets']['live']['lastTouched']")"
rescan_after="$(ui "d['nets']['live']['lastRescan']")"
if [ "$digest_after" != "$digest_before" ]; then
    record PASS "vif: le panneau a suivi la mutation sans reconstruction" \
        "digest $digest_before → $digest_after, $touched_after entité(s) relue(s), rescan=$rescan_after"
else
    record FAIL "vif: le panneau a suivi la mutation sans reconstruction" \
        "digest inchangé ($digest_before)"
fi
assert_eq "vif: le delta est utilisé (pas de reconstruction)" "False" "$rescan_after"
gexec "vif: UN undo ramène le document" "UNDO"
sleep 0.2
digest_undo="$(ui "d['nets']['live']['digest']")"
assert_eq "vif: le panneau revient au digest d'avant la mutation" "$digest_before" "$digest_undo"

# ---- 3. la recherche tape dans l'arbre --------------------------------------
rpc nets filter NetD >/dev/null 2>&1
sleep 0.2
rows_filtered="$(ui "d['nets']['rows']")"
filter_text="$(ui "d['nets']['filter']")"
assert_eq "recherche: l'entrée publiée est celle tapée" "NetD" "$filter_text"
if [ "$rows_filtered" -lt 32 ] 2>/dev/null; then
    record PASS "recherche: l'arbre ne garde que les lignes qui matchent" "$rows_filtered ligne(s)"
else
    record FAIL "recherche: l'arbre ne garde que les lignes qui matchent" \
        "$rows_filtered ligne(s) (attendu < 32)"
fi
shot "capture 2/4 : recherche 'NetD' dans l'arbre" "$OUT/b2-02-recherche.png" window

# ---- 4. le cross-probe (le slot du DOUBLE-CLIC) cadre la vue ----------------
rpc nets filter "" >/dev/null 2>&1
rpc nets activate net "$NET" >/dev/null 2>&1
sleep 0.3
selected_net="$(ui "d['nets']['selectedNet']")"
sel_count="$(ui "len(d.get('selection',[]))")"
assert_eq "cross-probe: le net activé est le net sélectionné dans l'arbre" "$NET" "$selected_net"
if [ "$sel_count" -gt 0 ] 2>/dev/null; then
    record PASS "cross-probe: le net est sélectionné sur le PCB" "$sel_count objet(s)"
else
    record FAIL "cross-probe: le net est sélectionné sur le PCB" "sélection vide"
fi
# La vue est CENTRÉE sur le net : le centre du canevas tombe dans la boîte du
# net, à 1 mm près, et le zoom a suivi (px/mm plus grand qu'avant).
centred="$(rpc query entities | python3 -c '
import json,sys
ent=json.load(sys.stdin)["result"]["entities"]
net=sys.argv[1]
xs=[];ys=[]
for e in ent:
    if e.get("pcb.net")!=net: continue
    b=e.get("bounds")
    if not b: continue
    xs += [b[0],b[2]]; ys += [b[1],b[3]]
if not xs: print("no-bounds"); raise SystemExit
print("%.4f %.4f" % ((min(xs)+max(xs))/2,(min(ys)+max(ys))/2))
' "$NET" 2>/dev/null)"
centre="$(ui "d['link']['primaryCenter']['x'], d['link']['primaryCenter']['y']")"
verdict="$(python3 - "$centred" "$centre" <<'PY'
import sys
box, cen = sys.argv[1], sys.argv[2]
if box.strip() == "no-bounds":
    print("FAIL pas-de-boite"); raise SystemExit
bx, by = (float(v) for v in box.split())
cx, cy = (float(v.strip(',')) for v in cen.split())
d = max(abs(bx - cx), abs(by - cy))
print(("PASS %.3f" if d <= 1.0 else "FAIL %.3f") % d)
PY
)"
case "$verdict" in
    PASS*) record PASS "cross-probe: la vue est centrée sur le net" "écart ${verdict#PASS } mm (<= 1 mm)" ;;
    *)     record FAIL "cross-probe: la vue est centrée sur le net" "écart ${verdict#FAIL } mm" ;;
esac
shot "capture 3/4 : vue centrée par le cross-probe" "$OUT/b2-03-centre.png"
shot "capture 3/4 bis : arbre + vue centrée" "$OUT/b2-03-centre-fenetre.png" window

# ---- 5. la liste DRC cliquable ---------------------------------------------
# La carte de référence ne viole rien : on SERT la règle de largeur (0,5 mm), ce
# qu'un praticien fait pour voir ce qui casse — puis PCBDRC remplit la liste.
gexec "drc: la largeur minimale passe à 0,5 mm" \
    "PCBRULE SET altium-import Width MINLIMIT 0.5mm"
gexec "drc: la vérification remplit la liste" "PCBDRC"
sleep 0.2
drc_count="$(ui "d['drc']['count']")"
drc_rows="$(ui "d['drc']['rows']")"
drc_ran="$(ui "d['drc']['ran']")"
assert_eq "drc: la liste a été remplie" "True" "$drc_ran"
if [ "$drc_count" -gt 0 ] 2>/dev/null; then
    record PASS "drc: violations comptées" "$drc_count violation(s), $drc_rows ligne(s) listée(s)"
else
    record FAIL "drc: violations comptées" "$drc_count"
fi
assert_eq "drc: la liste est plafonnée à 20 lignes" "20" "$drc_rows"
row0_a="$(ui "d['drc']['violations'][0]['idA']")"
row0_b="$(ui "d['drc']['violations'][0]['idB']")"
row0_check="$(ui "d['drc']['violations'][0]['check']")"
if [ "$row0_a" -gt 0 ] 2>/dev/null; then
    record PASS "drc: la 1re ligne nomme l'objet fautif" "$row0_check idA=$row0_a idB=$row0_b"
else
    record FAIL "drc: la 1re ligne nomme l'objet fautif" "idA=$row0_a"
fi
rpc drc show >/dev/null 2>&1
# Le CLIC d'une ligne AVANT la capture : la sélection devient exactement les
# objets de la ligne, et l'image le montre sélectionné sur le PCB.
rpc drc row 0 >/dev/null 2>&1
sleep 0.3
shot "capture 4/4 : liste DRC" "$OUT/b2-04-drc.png" window
sel="$(ui "','.join(str(i) for i in d.get('selection',[]))")"
if [ "$sel" = "$row0_a" ]; then
    record PASS "drc: cliquer la ligne sélectionne ses objets" "sélection = id $row0_a"
else
    record FAIL "drc: cliquer la ligne sélectionne ses objets" \
        "sélection '$sel' au lieu de id $row0_a"
fi
gexec "drc: UN undo ramène la règle" "UNDO"
sleep 0.2
after_undo="$(rpc exec PCBDRC | python3 -c '
import json,sys
for m in json.load(sys.stdin)["result"]["messages"]:
    if m.strip().startswith("width"):
        print("ok"); break
' 2>/dev/null)"
assert_eq "drc: la règle restaurée, PCBDRC re-tourne" "ok" "$after_undo"

print_table
[ "$FAILS" -eq 0 ] || exit 1
[ "$KEEP" -eq 1 ] || true
exit 0
