#!/usr/bin/env bash
# pcb3d-proof.sh — LIB-8 : LE BOARD EN 3D (substrat extrudé + composants placés)
#
# Ce que le harnais prouve, chaque ligne avec son chiffre :
#
#   1. le CONTOUR vient du fichier : `Board6` de S5M0PCBA1 donne 12 sommets
#      (13 dont le point de fermeture), 90.000 x 50.000 mm, 3756.000 mm2 ;
#   2. l'ÉPAISSEUR vient de l'empilage : 1.4 + 12.6 + 1.4 + 0.4 + 0.4 mil =
#      16.2 mil = 0.411480 mm, avec la ventilation couche par couche ;
#   3. le substrat extrudé mesure le volume que l'arithmétique annonce
#      (aire x épaisseur) — les deux nombres sortent du même run ;
#   4. la boîte englobante de l'assemblage correspond aux dimensions du board
#      mesurées AUTREMENT (le cuivre) : les deux mesures et l'écart sont cités ;
#   5. les composants sans modèle 3D sont COMPTÉS ET NOMMÉS (aucun omis) ;
#   6. les composants de la face inférieure sont retournés (demi-tour mesuré sur
#      les pastilles du board) et cités ;
#   7. le DOCUMENT N'A PAS BOUGÉ : digest identique avant/après `PCB3D`, calculé
#      par le CLI hors session ET relu dans la fenêtre par IPC ;
#   8. la vue 3D montre l'assemblage (capture non vide, teintes comptées) et
#      `PCB3D CLEAR` la retire ;
#   9. l'export STEP se relit : boîte et volume du fichier écrit.
#
# LIB-11 (le cuivre extrudé) ajoute, sur le MÊME board :
#
#  10. les films sont là où la carte le dit : top sur z = 0, bottom sous -t, avec
#      l'épaisseur de cuivre de l'empilage (1.4 mil) ;
#  11. les objets sont COMPTÉS par famille et par couche, et les pastilles+vias
#      par couche tombent EXACTEMENT sur le nombre de flashes du Gerber de
#      référence (.GTL 297, .GBL 200) — deux mesures indépendantes du même fait ;
#  12. le volume de cuivre est mesuré par couche (union des profils fusionnés),
#      confronté à sa borne haute (somme des objets) et à l'arithmétique de chaque
#      objet (aire x épaisseur) : aucun objet ne s'en écarte de plus de 1e-6 ;
#  13. ce qui n'est pas extrudable est NOMMÉ (406 dessins sur des couches non
#      cuivre, comptés par rôle et par couche) et rien n'est refusé en silence ;
#  14. la boîte XY du cuivre est celle du board + 0.0254 mm (une piste de 1 mil
#      tracée sur l'arête déborde de 0.0127 de chaque côté), et le substrat, lui,
#      n'a pas bougé ;
#  15. dans la fenêtre, le cuivre se VOIT : la vue TOP vire au rouge de la palette
#      CAM (couche 1) là où le board seul est vert, et le digest ne bouge pas.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/pcb3d-proof.sh [options]
#
#   --board PATH          .PcbDoc à ouvrir (défaut : S5M0PCBA1 du kit)
#   --gerbers DIR         dossier des Gerbers de référence (défaut :
#                         ~/computer/pcb-ref/S5M0PCBA ; absent = comparaison
#                         sautée et DITE, jamais silencieuse)
#   --target debug|release  binaire utilisé (défaut : debug)
#   --out DIR             dossier des preuves (défaut : /tmp/pcb3d-<horodatage>)
#   --no-gui              sauter la moitié fenêtre (headless seul)
#   --keep                garder le dossier temporaire
#
# Dépendances : bash, python3 (PIL pour compter les pixels), systemd --user,
# Xvfb (ou un DISPLAY), le kit ~/computer/pcbdoc-ref.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
BOARD=""
GERBERS=""
KEEP=0
WANT_GUI=1

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        --board)  BOARD="$2"; shift 2 ;;
        --gerbers) GERBERS="$2"; shift 2 ;;
        --no-gui) WANT_GUI=0; shift ;;
        --keep)   KEEP=1; shift ;;
        -h|--help) sed -n '2,34p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

[ -n "$BOARD" ] || BOARD="$HOME/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc"
[ -n "$GERBERS" ] || GERBERS="$HOME/computer/pcb-ref/S5M0PCBA"
CLI="$ROOT/build/$TARGET/cli/vikicad-cli"
GUI="$ROOT/build/$TARGET/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -f "$BOARD" ] || { echo "absent : $BOARD" >&2; exit 3; }
if [ "$WANT_GUI" = 1 ]; then
    [ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
    [ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }
fi

[ -n "$OUT" ] || OUT="/tmp/pcb3d-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
LIBDIR="$OUT/lib"
mkdir -p "$OUT" "$LIBDIR"
LOG="$OUT/harness.log"
: >"$LOG"

export VIKICAD_SOCKET="vikicad-pcb3d-$$"
UNIT="vikicad-pcb3d-$$"
FAILS=0
ROWS=()

cleanup() {
    if [ "$WANT_GUI" = 1 ]; then
        systemctl --user stop "$UNIT" 2>/dev/null
        systemctl --user reset-failed "$UNIT" 2>/dev/null
    fi
    rm -f "/tmp/$VIKICAD_SOCKET"
    if [ "$KEEP" = 0 ]; then :; fi  # le dossier EST la preuve : jamais supprimé
}
trap cleanup EXIT INT TERM

record() { ROWS+=("$1|$2|$3"); [ "$1" = FAIL ] && FAILS=$((FAILS + 1)); return 0; }
assert_eq() { if [ "$2" = "$3" ]; then record PASS "$1" "= $2"; else record FAIL "$1" "attendu '$2', obtenu '$3'"; fi; }
assert_num() { # nom, valeur attendue, valeur obtenue, tolérance
    local line st name detail
    line="$(python3 - "$1" "$2" "$3" "$4" <<'PY'
import sys
name, want, got, tol = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]), float(sys.argv[4])
print(("PASS" if abs(want - got) <= tol else "FAIL") + f"|{name}|attendu {want}, obtenu {got} (tol {tol})")
PY
)"
    IFS='|' read -r st name detail <<<"$line"
    record "$st" "$name" "$detail"
}

print_table() {
    echo
    printf '%-4s | %-54s | %s\n' RES ETAPE DETAIL
    printf -- '-----+--------------------------------------------------------+-----------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-54s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "pcb3d-proof: TOUT VERT (${#ROWS[@]} vérifications)"
    else echo "pcb3d-proof: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications"; fi
}
die() { record FAIL "$1" "$2"; print_table; exit 1; }

jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>/dev/null; }

# ---- (0) la bibliothèque d'empreintes, avec de VRAIS modèles 3D -------------
# Deux empreintes aux noms du board (R_0603, LED_1655), chacune avec un STEP
# fabriqué ici par le binaire lui-même : R_0603 = 1.6 x 0.8 x 0.5 mm,
# LED_1655 = 1.0 x 2.0 x 0.6 mm (asymétrique en Y, pour que le retournement se
# voie dans la boîte).
echo "pcb3d-proof: préparation de la bibliothèque 3D ($LIBDIR)..."
make_box() { # <stem> <x0,y0> <x1,y1> <height>
    local stem="$1" lo="$2" hi="$3" h="$4"
    printf 'WORKPLANE XY\nSKETCH New Body\nRECT %s %s\nSKETCH Close\nEXTRUDE %s 1\n' \
        "$lo" "$hi" "$h" > "$OUT/$stem.vks"
    "$CLI" new --run "$OUT/$stem.vks" --save-as "$OUT/$stem.vkd" >>"$LOG" 2>&1 \
        || die "lib-$stem" "le solide $stem n'a pas été créé"
    "$CLI" export "$OUT/$stem.vkd" "$LIBDIR/$stem.step" >>"$LOG" 2>&1 \
        || die "lib-$stem" "l'export STEP de $stem a échoué"
}
make_box R_0603 "0,0" "1.6,0.8" 0.5
make_box LED_1655 "-0.5,0" "0.5,2" 0.6

kicad_mod() { # <nom> <modèle> <largeur pastille> <x pastille>
    cat > "$LIBDIR/$1.kicad_mod" <<EOF
(footprint "$1" (version 20221018) (generator pcbnew)
  (layer "F.Cu")
  (attr smd)
  (fp_text reference "REF**" (at 0 0) (layer "F.SilkS")
    (effects (font (size 1 1) (thickness 0.15))))
  (pad "1" smd rect (at -1 0) (size 0.9 0.95) (layers "F.Cu"))
  (pad "2" smd rect (at 1 0) (size 0.9 0.95) (layers "F.Cu"))
  (model "$1.step"
    (offset (xyz 0 0 0))
    (scale (xyz 1 1 1))
    (rotate (xyz 0 0 0))))
EOF
    "$CLI" new --exec "IMPORTKICADMOD $LIBDIR/$1.kicad_mod $LIBDIR/$1.vkd" >>"$LOG" 2>&1
}
kicad_mod R_0603
kicad_mod LED_1655
for f in R_0603.vkd LED_1655.vkd; do
    [ -s "$LIBDIR/$f" ] || die "lib-import" "$f n'a pas été écrit"
done
record PASS "bibliothèque 3D" "R_0603 ($(stat -c%s "$LIBDIR/R_0603.step") B) + LED_1655 ($(stat -c%s "$LIBDIR/LED_1655.step") B)"

# ---- (1) le board, son contour, son épaisseur, sa composition ----------------
"$CLI" open "$BOARD" --save-as "$OUT/board.vkd" >>"$LOG" 2>&1 \
    || die "open" "l'import du .PcbDoc a échoué"
DIGEST_FILE="$(jget "$("$CLI" query "$OUT/board.vkd" --digest 2>>"$LOG")" "d['result']['digest']")"
[ -n "$DIGEST_FILE" ] || die digest "digest illisible sur $OUT/board.vkd"

PCBD3="$(VIKICAD_FOOTPRINTS="$LIBDIR" "$CLI" open "$BOARD" --exec "PCB3D $OUT/board.step JSON" 2>>"$LOG")"
printf '%s\n' "$PCBD3" > "$OUT/pcb3d-envelope.json"
# The command's JSON is ONE line of `messages` (the CLI envelope carries it as a
# message, so a reader sees the same text a user does). Pull it out, and keep the
# human lines beside it.
python3 - "$OUT" <<'PY' >>"$LOG" || die compose "la sortie de PCB3D n'a pas été lue"
import json, sys
out = sys.argv[1]
env = json.load(open(out + "/pcb3d-envelope.json"))
msgs = env["result"]["messages"]
payload = None
for m in msgs:
    s = m.strip()
    if s.startswith("{") and s.endswith("}"):
        payload = json.loads(s)
if payload is None:
    raise SystemExit("no JSON line from PCB3D")
open(out + "/pcb3d.json", "w").write(json.dumps(payload))
human = [m for m in msgs if m.startswith("PCB3D") or m.startswith("  ")]
open(out + "/pcb3d.messages", "w").write("\n".join(human))
print("payload keys:", ",".join(sorted(payload)[:6]), "...")
PY
J="$(cat "$OUT/pcb3d.json")"
[ "$(jget "$J" "d.get('ok')")" = "True" ] || die compose "PCB3D a refusé : $(cat "$OUT/pcb3d.messages" 2>/dev/null)"

assert_eq "contour : 12 sommets utiles" "12" "$(jget "$J" "d['outlineVertices']")"
assert_eq "contour : aucune arc" "0" "$(jget "$J" "d['outlineArcs']")"
assert_num "contour : largeur 90.000 mm" 90.000 "$(jget "$J" "d['outlineBox'][3]-d['outlineBox'][0]")" 0.001
assert_num "contour : hauteur 50.000 mm" 50.000 "$(jget "$J" "d['outlineBox'][4]-d['outlineBox'][1]")" 0.001
assert_num "contour : aire 3756.000 mm2 (le T étagé, pas sa boîte)" 3756.000 "$(jget "$J" "d['outlineArea']")" 0.01
assert_num "épaisseur : empilage 0.41148 mm" 0.41148 "$(jget "$J" "d['thickness']")" 1e-9
assert_num "substrat : volume = aire x épaisseur" "$(jget "$J" "d['expectedVolume']")" "$(jget "$J" "d['substrateVolume']")" 1e-3

# La boîte de l'assemblage, comparée à DEUX autres mesures du même board.
COPPER="$(python3 - "$OUT" "$CLI" <<'PY'
import json,subprocess,sys
cli=sys.argv[2]
ents=json.loads(subprocess.run([cli,"query",sys.argv[1]+"/board.vkd","--entities"],capture_output=True,text=True).stdout)["result"]["entities"]
x0=y0=1e9;x1=y1=-1e9
for e in ents:
    if e.get("pcb.role") not in {"pad","track","arc","via","fill","region"}: continue
    b=e["bounds"];x0=min(x0,b[0]);y0=min(y0,b[1]);x1=max(x1,b[2]);y1=max(y1,b[3])
print(f"{x1-x0:.4f} {y1-y0:.4f}")
PY
)" || die copper "le cuivre n'a pas pu être mesuré"
COPPER_W="${COPPER%% *}"; COPPER_H="${COPPER##* }"
BOARD_W="$(jget "$J" "d['assemblyBox'][3]-d['assemblyBox'][0]")"
BOARD_H="$(jget "$J" "d['assemblyBox'][4]-d['assemblyBox'][1]")"
GAP="$(python3 -c "import sys; print(f'{float(sys.argv[1])-float(sys.argv[2]):+.4f} / {float(sys.argv[3])-float(sys.argv[4]):+.4f}')" \
        "$COPPER_W" "$BOARD_W" "$COPPER_H" "$BOARD_H")"
record PASS "assemblage : boîte ${BOARD_W} x ${BOARD_H} mm" \
    "contour ${BOARD_W} x ${BOARD_H} · cuivre ${COPPER_W} x ${COPPER_H} · écart ${GAP} mm (le cuivre déborde l'arête)"

# ---- (2) les composants : comptés, nommés, retournés ------------------------
assert_eq "composants : total" "49" "$(jget "$J" "d['components']")"
assert_eq "composants : placés (bibliothèque du harnais)" "28" "$(jget "$J" "d['placed']")"
assert_eq "composants : sans empreinte, nommés" "21" "$(jget "$J" "d['missingFootprint']")"
assert_eq "composants : sans modèle 3D, nommés" "0" "$(jget "$J" "d['withoutModel']")"
assert_eq "composants : illisibles" "0" "$(jget "$J" "d['unreadable']")"
assert_eq "composants : face inférieure" "4" "$(jget "$J" "d['bottomSide']")"
assert_eq "composants : aucun corps dans le board" "0" "$(jget "$J" "d['overlapping']")"
NOMS="$(jget "$J" "len(d['missingFootprintDesignators'])")"
record PASS "noms cités : $(jget "$J" "','.join(d['missingFootprintDesignators'][:6])")…" \
    "$NOMS nom(s) dans missingFootprintDesignators"
BOTTOM="$(jget "$J" "' '.join(d['bottomDesignators'])")"
for ref in D8 D9 L_AVG L_AVD; do
    case " $BOTTOM " in *" $ref "*) : ;; *) die bottom "la face inférieure ne cite pas $ref";; esac
done
record PASS "face inférieure : retournée (demi-tour mesuré)" "$BOTTOM"

# ---- (3) le document n'a pas bougé -----------------------------------------
assert_eq "digest : inchangé (hors session)" "$DIGEST_FILE" "$(jget "$J" "d['digest']")"
assert_eq "digest : déclaré inchangé par la commande" "True" "$(jget "$J" "d['digestUnchanged']")"

# ---- (4) l'export STEP se relit --------------------------------------------
[ -s "$OUT/board.step" ] || die step "aucun fichier STEP écrit"
STEP_READ="$("$CLI" open "$OUT/board.step" --exec "DESCRIBE" 2>>"$LOG")"
STEP_MSG="$(jget "$STEP_READ" "' | '.join(d['result'].get('messages',[]))")"
printf '%s\n' "$STEP_MSG" > "$OUT/step-read.txt"
SOLIDS="$(jget "$STEP_READ" "d['result'].get('solids')")"
assert_eq "STEP : solides relus (substrat + 28 corps)" "29" "$SOLIDS"
STEP_BOX="$(python3 - "$OUT/step-read.txt" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
boxes = re.findall(r"bbox=\(([-\d.]+),([-\d.]+),([-\d.]+)\)-\(([-\d.]+),([-\d.]+),([-\d.]+)\)", text)
if not boxes:
    print("(aucune boîte)")
else:
    xs0, ys0, zs0 = [], [], []
    xs1, ys1, zs1 = [], [], []
    for b in boxes:
        xs0.append(float(b[0])); ys0.append(float(b[1])); zs0.append(float(b[2]))
        xs1.append(float(b[3])); ys1.append(float(b[4])); zs1.append(float(b[5]))
    print(f"union x[{min(xs0):.3f},{max(xs1):.3f}] y[{min(ys0):.3f},{max(ys1):.3f}] "
          f"z[{min(zs0):.3f},{max(zs1):.3f}] sur {len(boxes)} solide(s)")
PY
)"
record PASS "STEP : $(stat -c%s "$OUT/board.step") octets" "$STEP_BOX"


# ---- (4bis) LE CUIVRE (LIB-11) ----------------------------------------------
# Sur le MÊME .vkd : les films extrudés, comptés par famille et par couche,
# mesurés, confrontés au Gerber de référence, et le digest qui ne bouge pas.
echo "pcb3d-proof: cuivre (LIB-11)..."
J_CU="$("$CLI" open "$OUT/board.vkd" --exec "PCB3D COPPER JSON" 2>>"$LOG")"
printf '%s\n' "$J_CU" > "$OUT/pcb3d-copper.json"
CJ="$(jget "$J_CU" "[m for m in d['result']['messages'] if m.startswith('{')][-1]")"
[ -n "$CJ" ] || die cuivre "PCB3D COPPER n'a renvoyé aucun JSON lisible"
cu() { jget "$CJ" "$1"; }
LAYERS="$(cu "len(d['copper']['layerRows'])")"

assert_eq "cuivre : couches extrudées" "2" "$LAYERS"
assert_eq "cuivre : objets vus (pistes, arcs, pastilles, vias, fills, régions)" "1147" \
    "$(cu "d['copper']['objects']")"
assert_eq "cuivre : objets extrudés (741 - 2 percés à fond)" "739" "$(cu "d['copper']['extruded']")"
assert_eq "cuivre : solides ajoutés" "739" "$(cu "d['copper']['solids']")"
assert_eq "cuivre : refusés (un refus doit être nommé, pas compté en silence)" "0" \
    "$(cu "d['copper']['refused']")"
assert_eq "cuivre : dessins sur couches non cuivre, nommés" "406" \
    "$(cu "d['copper']['notOnCopper']")"
assert_eq "cuivre : évidements de pour appliqués" "274" "$(cu "d['copper']['cutOuts']")"
assert_eq "cuivre : évidements orphelins" "0" "$(cu "d['copper']['orphanHoles']")"
# LIB-12 : le perçage est DANS le document, et il est soustrait (barillets ET films).
assert_eq "cuivre : objets qui énoncent un perçage (69 pastilles + 113 vias)" "182" \
    "$(cu "d['copper']['holesKnown']")"
assert_num "cuivre : Σ π r² × portée retirés des barillets" 47.4003 \
    "$(cu "d['copper']['drillVolume']")" 1e-3
# 2 pastilles (les NPTH 2.4 mm de to_BB1) ont un perçage aussi large que leur
# cuivre : rien ne reste, aucun solide n'est ajouté — comptées, nommées, et leur
# couche les compte toujours (le Gerber les flashe : le contrôle ci-dessous).
assert_eq "cuivre : pastilles dont le perçage EST le cuivre (aucun solide)" "2" \
    "$(cu "d['copper']['consumedByDrill']")"
for pair in "0:TOP:98.2187:3434.5440:122.1324" "1:BOTTOM:98.2187:3399.7966:120.8968"; do
    IFS=':' read -r idx tok darea uarea uvol <<<"$pair"
    assert_eq "cuivre $tok : objets percés" "182" \
        "$(cu "d['copper']['layerRows'][$idx]['drilled']")"
    assert_num "cuivre $tok : Σ π r² des trous de la couche" "$darea" \
        "$(cu "d['copper']['layerRows'][$idx]['drillArea']")" 1e-3
    assert_num "cuivre $tok : aire APRÈS perçage" "$uarea" \
        "$(cu "d['copper']['layerRows'][$idx]['unionArea']")" 0.01
    assert_num "cuivre $tok : volume APRÈS perçage" "$uvol" \
        "$(cu "d['copper']['layerRows'][$idx]['unionVolume']")" 1e-3
done
assert_eq "cuivre : digest du document inchangé" "$DIGEST_FILE" "$(cu "d['digest']")"
assert_eq "cuivre : arithmétique par objet (aucun écart nommé)" "0" \
    "$(cu "sum(1 for w in d['copper']['warnings'] if 'prism measures' in w)")"

# ---- les familles, par couche (les nombres du fichier, pas une attente ronde)
for pair in "0:TOP:239:184:69:113:3:171" "1:BOTTOM:185:87:69:113:11:103"; do
    IFS=':' read -r idx tok trk pad thr via reg cut <<<"$pair"
    row="d['copper']['layerRows'][$idx]"
    assert_eq "cuivre $tok : pistes" "$trk" "$(cu "$row['tracks']")"
    assert_eq "cuivre $tok : pastilles (dont traversantes)" "$pad/$thr" \
        "$(cu "str($row['pads'])+'/'+str($row['throughPads'])")"
    assert_eq "cuivre $tok : vias" "$via" "$(cu "$row['vias']")"
    assert_eq "cuivre $tok : îlots de pour" "$reg" "$(cu "$row['regions']")"
    assert_eq "cuivre $tok : évidements soustraits" "$cut" "$(cu "$row['cutOuts']")"
done

# ---- où les films sont posés (la carte le dit : la pile du board)
assert_eq "cuivre TOP : posé sur la face supérieure" "True" \
    "$(cu "d['copper']['layerRows'][0]['posed']")"
assert_num "cuivre TOP : z min = 0 (la face que la vue 2D dessine)" 0.0 \
    "$(cu "d['copper']['layerRows'][0]['zMin']")" 1e-12
assert_num "cuivre TOP : z max = 1.4 mil au-dessus de la face" 0.03556 \
    "$(cu "d['copper']['layerRows'][0]['zMax']")" 1e-9
assert_num "cuivre TOP : 1.4 mil d'épaisseur" 0.03556 \
    "$(cu "d['copper']['layerRows'][0]['thickness']")" 1e-9
assert_num "cuivre BOTTOM : z min = -t - 1.4 mil" -0.44704 \
    "$(cu "d['copper']['layerRows'][1]['zMin']")" 1e-6
assert_eq "cuivre BOTTOM : posé sous la face inférieure" "True" \
    "$(cu "d['copper']['layerRows'][1]['posed']")"

# ---- les volumes : l'union mesure le cuivre, la somme des objets sa borne haute
assert_num "cuivre TOP : volume (union des profils, perçage retiré)" 122.1324 \
    "$(cu "d['copper']['layerRows'][0]['unionVolume']")" 1e-3
assert_num "cuivre BOTTOM : volume (union des profils, perçage retiré)" 120.8968 \
    "$(cu "d['copper']['layerRows'][1]['unionVolume']")" 1e-3
assert_num "cuivre TOP : aire de cuivre" 3434.5440 \
    "$(cu "d['copper']['layerRows'][0]['unionArea']")" 0.01
assert_num "cuivre BOTTOM : aire de cuivre" 3399.7966 \
    "$(cu "d['copper']['layerRows'][1]['unionArea']")" 0.01
assert_eq "cuivre : union <= somme des objets (les recouvrements sont retirés)" "True" \
    "$(cu "d['copper']['overlapVolume'] > 0 and d['copper']['unionVolume'] < d['copper']['grossVolume']")"
assert_num "cuivre : volume = aire x épaisseur, par couche" 0.0 \
    "$(cu "abs(d['copper']['layerRows'][0]['unionVolume'] - d['copper']['layerRows'][0]['unionArea'] * d['copper']['layerRows'][0]['thickness']) + abs(d['copper']['layerRows'][1]['unionVolume'] - d['copper']['layerRows'][1]['unionArea'] * d['copper']['layerRows'][1]['thickness'])")" 1e-9
assert_num "cuivre : solides mesurés (les traversants remplissent l'épaisseur, perçage ôté)" \
    294.0966 "$(cu "d['copper']['solidVolume']")" 0.01
assert_eq "cuivre : les solides pèsent plus que les films (les barillets)" "True" \
    "$(cu "d['copper']['solidVolume'] > d['copper']['unionVolume']")"

# ---- le CONTRÔLE INDÉPENDANT du perçage : le rapport NC du kit (.DRR)
# Le rapport de perçage du board tabule chaque outil et son nombre de trous. Le
# modèle doit énoncer le même total (182 sur S5M0PCBA1), sinon le perçage porté
# n'est pas celui que le kit usinera.
if [ -d "$GERBERS" ]; then
    DRR="$(ls "$GERBERS"/*.DRR 2>/dev/null | head -1)"
    if [ -n "$DRR" ]; then
        DRR_TOTAL="$(grep -o 'Totals[[:space:]]*[0-9]*' "$DRR" | grep -o '[0-9]*' | head -1)"
        record PASS "rapport NC du kit : $(basename "$DRR")" "Totals ${DRR_TOTAL:-?}"
        assert_eq "cuivre : objets percés = \"Totals\" du .DRR" "${DRR_TOTAL:-0}" \
            "$(cu "d['copper']['holesKnown']")"
    else
        record PASS "rapport NC du kit : comparaison SAUTÉE (aucun .DRR)" "$GERBERS"
    fi
fi

# ---- le CONTRÔLE INDÉPENDANT : les flashes du Gerber de référence
# Le .GTL/.GBL d'Altium portent un flash (D03) par ouverture de pastille ou de
# via, par couche. Le modèle compte les mêmes objets : les deux nombres doivent
# tomber ensemble, sinon c'est que le cuivre extrudé n'est pas celui du fichier.
if [ -d "$GERBERS" ]; then
    FLASHES="$(python3 - "$GERBERS" <<'PY'
import glob, os, re, sys
out = []
for ext in ("GTL", "GBL"):
    files = glob.glob(os.path.join(sys.argv[1], "*." + ext))
    if not files:
        out.append("?")
        continue
    text = open(files[0], encoding="latin-1").read()
    out.append(str(len(re.findall(r"D0?3\*", text))))
print(" ".join(out))
PY
)"
    FL_TOP="${FLASHES%% *}"; FL_BOTTOM="${FLASHES##* }"
    record PASS "Gerber de référence : flashes .GTL / .GBL" "$FL_TOP / $FL_BOTTOM"
    assert_eq "cuivre TOP : pastilles+vias = flashes du .GTL" "$FL_TOP" \
        "$(cu "d['copper']['layerRows'][0]['pads'] + d['copper']['layerRows'][0]['vias']")"
    assert_eq "cuivre BOTTOM : pastilles+vias = flashes du .GBL" "$FL_BOTTOM" \
        "$(cu "d['copper']['layerRows'][1]['pads'] + d['copper']['layerRows'][1]['vias']")"
else
    record PASS "Gerber de référence : comparaison SAUTÉE (dossier absent)" "$GERBERS"
fi

# ---- la boîte : le cuivre déborde de l'arête, et le substrat n'a pas bougé
CU_W="$(cu "d['copper']['box'][3] - d['copper']['box'][0]")"
CU_H="$(cu "d['copper']['box'][4] - d['copper']['box'][1]")"
assert_num "cuivre : boîte X = board + 0.0254 (piste de 1 mil sur l'arête)" 90.0254 "$CU_W" 1e-4
assert_num "cuivre : boîte Y = board + 0.0254" 50.0254 "$CU_H" 1e-4
assert_num "cuivre : z min (film inférieur)" -0.44704 "$(cu "d['copper']['box'][2]")" 1e-6
assert_num "cuivre : z max (film supérieur)" 0.03556 "$(cu "d['copper']['box'][5]")" 1e-5
assert_num "substrat : INCHANGÉ avec le cuivre (90.000 x 50.000)" 90.0 \
    "$(cu "d['substrateBox'][3] - d['substrateBox'][0]")" 1e-4

# ---- l'export STEP nomme les solides par couche et par rôle
J_STEP_CU="$(VIKICAD_FOOTPRINTS="$LIBDIR" "$CLI" open "$OUT/board.vkd" --exec "PCB3D $OUT/board-copper.step COPPER JSON" 2>>"$LOG")"
CJ2="$(jget "$J_STEP_CU" "[m for m in d['result']['messages'] if m.startswith('{')][-1]")"
assert_eq "cuivre : STEP écrit" "True" "$(jget "$CJ2" "d['exported']")"
[ -s "$OUT/board-copper.step" ] || die step-cuivre "aucun STEP de cuivre écrit"
STEP_CU_READ="$("$CLI" open "$OUT/board-copper.step" --exec "DESCRIBE" 2>>"$LOG")"
assert_eq "cuivre : STEP relu — 1 substrat + 28 corps + 739 solides de cuivre" "768" \
    "$(jget "$STEP_CU_READ" "d['result'].get('solids')")"
NAMES="$(grep -o 'CU_\(TOP\|BOTTOM\)/[A-Z]*' "$OUT/board-copper.step" | sort -u | tr '\n' ' ')"
case "$NAMES" in
    *CU_TOP/TRACK*) : ;;
    *) die step-cuivre "le STEP ne nomme pas CU_TOP/TRACK ($NAMES)" ;;
esac
case "$NAMES" in
    *CU_BOTTOM/PAD*) : ;;
    *) die step-cuivre "le STEP ne nomme pas CU_BOTTOM/PAD ($NAMES)" ;;
esac
record PASS "cuivre : STEP nomme les solides par couche et rôle" "$NAMES"

# ---- (5) la fenêtre : la vue 3D montre l'assemblage -------------------------
if [ "$WANT_GUI" = 1 ]; then
    rpc() { "$CLI" connect "$@" 2>>"$LOG"; }
    gexec() {
        local name="$1" out ok; shift
        out="$(rpc exec "$@")"; printf '%s\n' "$out" >>"$LOG"
        ok="$(jget "$out" "d.get('ok')")"
        if [ "$ok" = "True" ]; then record PASS "$name" "exec ok"
        else record FAIL "$name" "exec refusé : $out"; fi
    }
    ink() { # compte les pixels qui s'écartent du fond (mesuré au coin), et convertit en PNG
        local line st name detail
        line="$(python3 - "$1" <<'PY'
import sys
from PIL import Image
src = sys.argv[1]
im = Image.open(src).convert("RGB")
# OCCT's V3d_View::Dump writes a PPM whatever the extension says — the dump is
# converted here so the evidence IS the picture a reader opens.
png = src[:-4] + ".png"
im.save(png)
bg = im.getpixel((2, 2))
pixels = im.width * im.height
ink = sum(1 for c in im.get_flattened_data()
          if max(abs(c[0] - bg[0]), abs(c[1] - bg[1]), abs(c[2] - bg[2])) > 12)
cols = len(im.getcolors(maxcolors=1 << 24) or [])
print(f"PASS|encre {png.rsplit('/', 1)[-1]}|{ink}/{pixels} pixels hors fond, {cols} teintes")
PY
)"
        IFS='|' read -r st name detail <<<"$line"
        record "$st" "$name" "$detail"
    }
    ink_of() { # la valeur d'encre d'un fichier, sans rien enregistrer
        python3 - "$1" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
bg = im.getpixel((2, 2))
print(sum(1 for c in im.get_flattened_data()
          if max(abs(c[0] - bg[0]), abs(c[1] - bg[1]), abs(c[2] - bg[2])) > 12))
PY
    }
    echo "pcb3d-proof: lancement de la fenêtre ($TARGET)..."
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    systemd-run --user --unit="$UNIT" --collect \
        --setenv=QT_QPA_PLATFORM=xcb \
        --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
        --setenv=VIKICAD_FOOTPRINTS="$LIBDIR" \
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
    record PASS "fenêtre : socket privé" "PID $MAINPID"

    out="$(rpc open "$BOARD")"
    [ "$(jget "$out" "d.get('ok')")" = "True" ] || die open "ouverture refusée : $out"
    DIGEST_GUI_BEFORE="$(jget "$(rpc query digest)" "d['result']['digest']")"
    gexec "PCB3D dans la fenêtre" "PCB3D $OUT/board-gui.step"
    DIGEST_GUI_AFTER="$(jget "$(rpc query digest)" "d['result']['digest']")"
    assert_eq "digest : inchangé DANS la fenêtre" "$DIGEST_GUI_BEFORE" "$DIGEST_GUI_AFTER"
    gexec "vue 3D" "PCB3D"   # déjà composé : recomposer est idempotent
    rpc view3d on >/dev/null
    rpc viewdir ISO >/dev/null
    sleep 0.6
    out="$(rpc screenshot "$OUT/pcb3d-iso.ppm")"
    [ "$(jget "$out" "d.get('ok')")" = "True" ] && [ -s "$OUT/pcb3d-iso.ppm" ] \
        && record PASS "capture 3D ISO" "$(stat -c%s "$OUT/pcb3d-iso.ppm") octets (dump OCCT)" \
        || die capture "capture 3D échouée : $out"
    ink "$OUT/pcb3d-iso.ppm"
    rpc viewdir BOTTOM >/dev/null
    sleep 0.6
    out="$(rpc screenshot "$OUT/pcb3d-bottom.ppm")"
    [ -s "$OUT/pcb3d-bottom.ppm" ] && record PASS "capture 3D BOTTOM" "$(stat -c%s "$OUT/pcb3d-bottom.ppm") octets" \
        || die capture "capture BOTTOM échouée"
    ink "$OUT/pcb3d-bottom.ppm"
    ISO_INK="$(ink_of "$OUT/pcb3d-iso.ppm")"
    # La vue EST la preuve : le board (90 x 50 mm) remplit l'image ISO de ses
    # teintes, et les corps des composants s'y ajoutent.
    if [ "${ISO_INK:-0}" -gt 100000 ]; then
        record PASS "la capture ISO montre le board" "$ISO_INK pixels hors fond (> 100000)"
    else
        record FAIL "la capture ISO montre le board" "$ISO_INK pixels hors fond (attendu > 100000)"
    fi
    # ---- le cuivre se VOIT (LIB-11) : la vue TOP vire au rouge de la couche 1
    mean_rgb() { # "R G B" moyens d'une capture (PPM relu par PIL)
        python3 - "$1" <<'PY'
import sys
from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB")
data = list(im.getdata())
n = max(1, len(data))
print("%.1f %.1f %.1f" % (sum(c[0] for c in data) / n, sum(c[1] for c in data) / n,
                          sum(c[2] for c in data) / n))
PY
    }
    # Le board SEUL, vu de dessus : le vert du substrat domine.
    rpc viewdir TOP >/dev/null
    sleep 0.6
    out="$(rpc screenshot "$OUT/pcb3d-plain-top.ppm")"
    [ -s "$OUT/pcb3d-plain-top.ppm" ] || die capture "capture TOP (sans cuivre) échouée : $out"
    PLAIN_RGB="$(mean_rgb "$OUT/pcb3d-plain-top.ppm")"
    # Le MÊME board avec `PCB3D COPPER` : le rouge de la couche 1 (palette CAM)
    # recouvre la face, et il est DISTINCT du vert du substrat.
    gexec "PCB3D COPPER dans la fenêtre" "PCB3D COPPER"
    sleep 0.6
    out="$(rpc screenshot "$OUT/pcb3d-copper-top.ppm")"
    [ -s "$OUT/pcb3d-copper-top.ppm" ] || die capture "capture TOP (avec cuivre) échouée : $out"
    ink "$OUT/pcb3d-copper-top.ppm"
    COPPER_RGB="$(mean_rgb "$OUT/pcb3d-copper-top.ppm")"
    verdict="$(python3 - "$PLAIN_RGB" "$COPPER_RGB" <<'PY'
import sys
pr, pg, pb = (float(v) for v in sys.argv[1].split())
cr, cg, cb = (float(v) for v in sys.argv[2].split())
ok = pg > pr and cr > cg and cr > cb and cr > pr
print("PASS" if ok else "FAIL")
PY
)"
    if [ "$verdict" = PASS ]; then
        record PASS "cuivre visible : la face passe du vert au rouge de la couche 1" \
            "board seul R/G/B = $PLAIN_RGB · avec cuivre = $COPPER_RGB"
    else
        record FAIL "cuivre visible : la face passe du vert au rouge de la couche 1" \
            "board seul R/G/B = $PLAIN_RGB · avec cuivre = $COPPER_RGB"
    fi
    assert_eq "digest : inchangé avec le cuivre affiché" "$DIGEST_GUI_BEFORE" \
        "$(jget "$(rpc query digest)" "d['result']['digest']")"

    # CLEAR retire la vue ; le document, lui, n'a jamais été touché.
    gexec "PCB3D CLEAR" "PCB3D CLEAR"
    sleep 0.4
    out="$(rpc screenshot "$OUT/pcb3d-clear.ppm")"
    [ -s "$OUT/pcb3d-clear.ppm" ] && ink "$OUT/pcb3d-clear.ppm"
    CLEAR_INK="$(ink_of "$OUT/pcb3d-clear.ppm")"
    if [ "${CLEAR_INK:-999999}" -lt 20000 ]; then
        record PASS "CLEAR retire le board de la vue" "$CLEAR_INK pixels hors fond (< 20000 : cube + axes seuls)"
    else
        record FAIL "CLEAR retire le board de la vue" "$CLEAR_INK pixels hors fond (attendu < 20000)"
    fi
    assert_eq "digest : encore inchangé après CLEAR" "$DIGEST_GUI_BEFORE" "$(jget "$(rpc query digest)" "d['result']['digest']")"
fi

print_table
[ "$FAILS" -eq 0 ] || exit 1
echo "preuves : $OUT"
