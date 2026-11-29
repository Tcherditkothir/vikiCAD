#!/usr/bin/env bash
# sch-ergo-bench.sh — S3.0 : harnais de mesure d'ergonomie du dessin de schéma.
#
# Rejoue les scénarios SA/SB/SC (docs/SPEC-ergonomie-schema.md) sur une cible, sous un
# Xvfb privé, et écrit un rapport JSON + texte avec des chiffres RÉELS : frappes, clics,
# dialogues modaux, secondes par action, et vérification de l'état final.
#
#   ./scripts/sch-ergo-bench.sh --scenario sb|sc|sa|all [--target eeschema|vikicad] [--out DIR]
#
# La référence est `eeschema` (KiCad 9.0.8) : c'est l'éditeur que l'option C aurait livré.
# La cible de goût est Altium (§7 de la fiche) ; `vikicad` n'a pas encore d'éditeur de
# schéma (S3), le harnais refuse donc honnêtement ce scénario au lieu de mesurer du vide.
#
# Règles de comptage (contrat, cf. SPEC §1) :
#   frappe   = un appui clavier (une combinaison ctrl+x compte pour 1)
#   frappe   = len(texte) pour une saisie de texte
#   clic     = un appui+relâchement de bouton de souris
#   dialogue = une fenêtre modale ouverte (comptée à l'ouverture, pas à la fermeture)
#   seconde  = temps mural, du premier geste au dernier, hors lancement de l'éditeur
#
set -uo pipefail

TARGET=eeschema
SCENARIO=all
OUT=""
KEEP=0
DISP=":93"
NEWVAL="220n"

while [ $# -gt 0 ]; do
    case "$1" in
        --target)   TARGET="$2"; shift 2 ;;
        --scenario) SCENARIO="$2"; shift 2 ;;
        --out)      OUT="$2"; shift 2 ;;
        --display)  DISP="$2"; shift 2 ;;
        --value)    NEWVAL="$2"; shift 2 ;;
        --keep)     KEEP=1; shift ;;
        -h|--help)  sed -n '2,22p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
FIXTURE="$ROOT/scripts/fixtures/ergo-sb/ergo-sb.kicad_sch"
[ -f "$FIXTURE" ] || { echo "fixture absente: $FIXTURE" >&2; exit 2; }

[ -n "$OUT" ] || OUT="/tmp/sch-ergo-bench-$(date +%Y%m%d-%H%M%S)"
# Toujours ABSOLU : le socket IPC privé est un CHEMIN (VIKICAD_SOCKET) ; un chemin
# relatif dépend du répertoire courant du lanceur et deux processus peuvent ne pas
# tomber sur le même fichier de socket.
OUT=$(realpath -m -- "$OUT")
WORK="$OUT/work"
mkdir -p "$WORK"
: >"$OUT/harness.log"

# ------------------------------------------------------------------ cible vikicad
# S3.3 : le MEME scenario, sur NOTRE editeur. Ce qui change, et rien de plus :
#   * le fixture est engendre dans notre format par
#     scripts/fixtures/make-ergo-vkd.sh — meme circuit, meme netlist (2 nets de
#     5 broches, 10 broches libres) ; le fixture eeschema n'est PAS touche ;
#   * les gestes sont de VRAIS gestes X11 sur la vraie fenetre (xdotool), pas des
#     appels IPC : l'IPC ne sert qu'a LIRE (cartographie monde->pixels, etat du
#     panneau), exactement comme `kicad-cli` sert de juge a la reference ;
#   * l'etat final est verifie par `vikicad-cli` sur le fichier enregistre, et par
#     le sha256 du document pour l'annulation (scenario SC).
V=0
if [ "$TARGET" = "vikicad" ]; then
    V=1
    BIN="$ROOT/build/debug/gui/vikicad"
    CLI="$ROOT/build/debug/cli/vikicad-cli"
    [ -x "$BIN" ] || { echo "cible vikicad: binaire absent ($BIN) — construire d'abord" >&2; exit 3; }
    [ -x "$CLI" ] || { echo "cible vikicad: $CLI absent — construire d'abord" >&2; exit 3; }
    export VIKICAD_CLI="$CLI"
fi

# `--scenario all` sur vikicad = TROIS mesures séparées, jamais un journal
# partagé : les gestes de SB ne doivent pas se retrouver dans le compte de SC
# (c'est la limite §7 de la SPEC pour la référence ; ici elle est traitée, pas
# reproduite).
if [ "$V" -eq 1 ] && [ "$SCENARIO" = "all" ]; then
    RC=0
    for s in sb sc sa; do
        "$0" --target vikicad --scenario "$s" --display "$DISP" --value "$NEWVAL" \
             --out "$OUT/$s" || RC=$?
    done
    python3 - "$OUT" <<'PY'
import json, os, sys
out = sys.argv[1]
runs = {}
for s in ('sb', 'sc', 'sa'):
    p = os.path.join(out, s, 'report.json')
    if os.path.exists(p):
        runs[s] = json.load(open(p))
keep = ('actions', 'modals_observed', 'gestures_span_s', 'latency_between_actions',
        'measurements', 'comparison')
agg = {
    'target': 'vikicad', 'scenario': 'all',
    'note': ("trois scénarios, trois journaux de gestes : chaque chiffre porte sur "
             "son propre scénario (SPEC §7)"),
    'runs': {k: {kk: v[kk] for kk in keep if kk in v} for k, v in runs.items()},
}
json.dump(agg, open(os.path.join(out, 'report.json'), 'w'), indent=2, ensure_ascii=False)
for s, v in runs.items():
    print('%-3s gestes=%-4s modaux=%s durée=%ss' %
          (s, v.get('actions', {}).get('total'), v.get('modals_observed'),
           v.get('gestures_span_s')))
PY
    echo "--- rapport agrégé: $OUT/report.json (détail: $OUT/{sb,sc,sa}/report.json) ---"
    exit "$RC"
fi

command -v xdotool >/dev/null || { echo "xdotool requis" >&2; exit 3; }
command -v Xvfb   >/dev/null || { echo "Xvfb requis" >&2; exit 3; }
if [ "$V" -eq 0 ]; then
    command -v kicad-cli >/dev/null || { echo "kicad-cli requis (juge de l'etat final)" >&2; exit 3; }
fi

# --------------------------------------------------------------------------- bus privé
# display et socket privés : on ne touche jamais à l'écran de Lex ni à son instance vikiCAD
export DISPLAY="$DISP"
export VIKICAD_SOCKET="$WORK/vikicad-bench.sock"
# config KiCad persistante : les dialogues de premier lancement ne coûtent qu'une fois
export KICAD_CONFIG_HOME="${KICAD_CONFIG_HOME:-$HOME/.cache/sch-ergo-bench/kicad-conf}"
mkdir -p "$KICAD_CONFIG_HOME"

ACT="$WORK/actions.log"
: >"$ACT"
MAXWIN=1
MODALS=0

log() { printf '%s\n' "$*" >>"$OUT/harness.log"; }

now() { printf '%s' "$EPOCHREALTIME"; }
ms() { local s=${EPOCHREALTIME/./}; printf '%s' "$((10#${s:0:13}))"; }

# --------------------------------------------------------------------- gestes comptés
k() {   # une frappe (ou une combinaison)
    printf '%s\tfrappe\t1\t%s\n' "$(now)" "$*" >>"$ACT"
    xdotool key --clearmodifiers "$@"
    dismiss_setup_dialogs
    sample_windows
}

typ() { # saisie de texte : comptée à la longueur
    printf '%s\tfrappe\t%s\ttype:%s\n' "$(now)" "${#1}" "$1" >>"$ACT"
    xdotool type --delay 25 "$1"
    dismiss_setup_dialogs
    sample_windows
}

clk() {
    printf '%s\tclic\t1\t%s,%s\n' "$(now)" "$1" "$2" >>"$ACT"
    xdotool mousemove "$1" "$2"
    sleep 0.12
    xdotool click 1
    sleep 0.25
    dismiss_setup_dialogs
    sample_windows
}

dblclk() { # double-clic : un geste, deux appuis (c'est le geste qui termine un fil dans eeschema)
    printf '%s\tclic\t1\tdouble:%s,%s\n' "$(now)" "$1" "$2" >>"$ACT"
    xdotool mousemove "$1" "$2"
    sleep 0.12
    xdotool click --repeat 2 --delay 90 1
    sleep 0.3
    dismiss_setup_dialogs
    sample_windows
}


named_windows() {
    local id t
    xdotool search --onlyvisible --name '.' 2>/dev/null | while read -r id; do
        t=$(xdotool getwindowname "$id" 2>/dev/null)
        [ -n "$t" ] && printf '%s\n' "$t"
    done
}

sample_windows() {
    local n
    n=$(named_windows | grep -c .)
    [ "$n" -gt "$MAXWIN" ] && MAXWIN=$n
    return 0
}

win_id_by_title() { xdotool search --onlyvisible --name "$1" 2>/dev/null | head -1; }

wait_title() { # wait_title <motif> <timeout_s> -> imprime l'id, rc 0 si trouvé
    local t=0 id limit=$(( $2 * 10 ))
    while [ "$t" -lt "$limit" ]; do
        id=$(win_id_by_title "$1")
        [ -n "$id" ] && { printf '%s' "$id"; return 0; }
        sleep 0.1; t=$((t + 1))
    done
    return 1
}

count_modal() { # count_modal <titre> : à appeler quand le dialogue vient d'apparaître
    MODALS=$((MODALS + 1))
    log "modal: $1"
}

# Dialogues d'installation de KiCad (premier lancement, une seule fois par config) :
# ils ne font pas partie du scénario, on les traite hors mesure, où qu'ils surgissent.
SETUP_TITLES=('Configure KiCad Settings Path' 'Welcome to KiCad' 'Symbol Library Table'
              'Configure Global Footprint Library Table' 'Remap Symbols')
dismiss_setup_dialogs() {
    local i id k
    for i in 1 2 3; do
        id=""
        for k in "${SETUP_TITLES[@]}"; do
            id=$(win_id_by_title "$k")
            [ -n "$id" ] && break
        done
        [ -z "$id" ] && return 0
        log "installation: $k traité hors mesure"
        dismiss_dialog "$id"
        sleep 1.5
    done
    return 0
}

# --------------------------------------------------------------------------- éditeur
launch_editor() { # launch_editor <fichier>
    local f="$1" i id
    Xvfb "$DISP" -screen 0 1280x720x24 >"$WORK/xvfb.log" 2>&1 &
    XVFB_PID=$!
    sleep 1
    eeschema "$f" >"$WORK/eeschema.log" 2>&1 &
    EDIT_PID=$!
    # premier lancement : eeschema ouvre ses dialogues d'installation AVANT la fenêtre
    # principale ; il faut donc les traiter pendant l'attente, pas après.
    local t=0
    while [ "$t" -lt 400 ]; do
        if [ -n "$(win_id_by_title 'Schematic Editor')" ]; then break; fi
        id=$(win_id_by_title 'Configure KiCad Settings Path')
        [ -z "$id" ] && id=$(win_id_by_title 'Welcome to KiCad')
        [ -z "$id" ] && id=$(win_id_by_title 'Symbol Library Table')
        [ -z "$id" ] && id=$(win_id_by_title 'Remap Symbols')
        if [ -n "$id" ]; then
            log "installation: dialogue de premier lancement traité (hors mesure)"
            dismiss_dialog "$id"
            sleep 2
            continue
        fi
        sleep 0.1; t=$((t + 1))
    done
    if [ -z "$(win_id_by_title 'Schematic Editor')" ]; then
        log "échec: fenêtre principale absente"
        stop_editor
        return 1
    fi
    sleep 1
    MAIN=$(win_id_by_title 'Schematic Editor')
    local ttl
    ttl=$(xdotool getwindowname "$MAIN" 2>/dev/null)
    case "$ttl" in
        *"no schematic loaded"*)
            log "échec: le document n'a pas été chargé ($ttl)"
            fail_shot; stop_editor; return 1 ;;
    esac
    # géométrie déterministe : zoom to fit (Home), curseur hors du dessin
    xdotool mousemove 640 650; sleep 0.2
    xdotool key Home; sleep 1.5
    HARNESS_T0=$(ms)
    return 0
}

dismiss_dialog() { # valide un dialogue de premier lancement (bouton par défaut = OK)
    local id="$1"
    xdotool windowactivate --sync "$id" 2>/dev/null
    sleep 0.3
    xdotool key --window "$id" Return 2>/dev/null
    sleep 1.2
    if xdotool getwindowname "$id" >/dev/null 2>&1; then
        eval "$(xdotool getwindowgeometry --shell "$id" 2>/dev/null)"
        clk $((X + WIDTH - 60)) $((Y + HEIGHT - 28))
        sleep 1
    fi
}

stop_editor() {
    local i=0
    [ -n "${EDIT_PID:-}" ] && kill "$EDIT_PID" 2>/dev/null
    while [ $i -lt 20 ] && [ -n "${EDIT_PID:-}" ] && kill -0 "$EDIT_PID" 2>/dev/null; do
        sleep 0.1; i=$((i + 1))
    done
    [ -n "${EDIT_PID:-}" ] && kill -9 "$EDIT_PID" 2>/dev/null
    [ -n "${XVFB_PID:-}" ] && kill "$XVFB_PID" 2>/dev/null
    sleep 0.5
    EDIT_PID=""; XVFB_PID=""
    # un verrou laissé par un éditeur tué fait échouer l'ouverture suivante
    find "$WORK" -maxdepth 1 -name '~*.lck' -delete 2>/dev/null
    return 0
}

# ----------------------------------------------------------------- géométrie du fixture
# zoom-to-fit de la feuille A4 du fixture, fenêtre 1280x720, grille 50 mils :
# les 5 condensateurs sont sur une rangée, les 5 résistances sur une autre.
CAP_X=(545 576 607 639 672)
CAP_Y=255
DLG_VALUE_X=400
DLG_VALUE_Y=212
DLG_OK_X=1128
DLG_OK_Y=617

# ------------------------------------------------------------------------ vérification
verify_file() { # verify_file <fichier> <nb attendu de NEWVAL> -> 0/1
    local f="$1" want="$2" got
    got=$(grep -c "(property \"Value\" \"$NEWVAL\"" "$f")
    log "verify: $got valeur(s) $NEWVAL, attendu $want"
    [ "$got" -eq "$want" ]
}

netlist_of() { # netlist_of <fichier> <sortie> : netlist débarrassée du chemin, de la date et du nom de feuille
    kicad-cli sch export netlist --output "$2" "$1" >/dev/null 2>&1 || return 1
    sed -i -E '/\(source |Sheetfile|\(date /d' "$2"
    return 0
}

sha_of() { sha256sum "$1" | cut -d' ' -f1; }

fail_n=0
fail_shot() { # capture l'écran et le titre des fenêtres quand une étape n'a pas convergé
    fail_n=$((fail_n + 1))
    ffmpeg -y -loglevel error -f x11grab -video_size 1280x720 -i "$DISP" -frames:v 1 \
        "$WORK/fail-$fail_n.png" 2>/dev/null
    { echo "--- fenêtres au moment de l'échec $fail_n ---"; named_windows; } >>"$OUT/harness.log"
    log "capture: $WORK/fail-$fail_n.png"
}

# édition de la valeur d'un symbole seul : clic, E, dialogue, cellule Value, OK
edit_one_value() { # edit_one_value <x> <y>
    clk "$1" "$2"
    k e
    if wait_title 'Symbol Properties' 6 >/dev/null; then
        count_modal 'Symbol Properties'
    else
        log "attendu: dialogue Symbol Properties absent"
        fail_shot
        return 1
    fi
    sleep 0.6
    clk "$DLG_VALUE_X" "$DLG_VALUE_Y"
    k ctrl+a
    typ "$NEWVAL"
    clk "$DLG_OK_X" "$DLG_OK_Y"
    sleep 1.2
    return 0
}

# ------------------------------------------------------------------------- scénario SB
# Changer la valeur de 5 condensateurs sélectionnés ensemble.
scenario_sb() {
    local f="$WORK/sb.kicad_sch" i
    cp "$FIXTURE" "$f"
    log "SB: fixture -> $f"
    launch_editor "$f" || return 1
    # sélection des 5 : clic + 4 shift+clics (KiCad n'offre pas la sélection par frappe)
    clk "${CAP_X[0]}" "$CAP_Y"
    printf '%s\tfrappe\t1\tshift\n' "$(now)" >>"$ACT"
    xdotool keydown shift
    for i in 1 2 3 4; do clk "${CAP_X[$i]}" "$CAP_Y"; done
    xdotool keyup shift
    sleep 0.8
    # tentative d'édition en place sur la sélection multiple
    k e
    sleep 1.5
    if [ -n "$(win_id_by_title 'Symbol Properties')" ]; then
        BULK_NOOP=0
        log "SB: édition en place sur sélection multiple disponible"
        count_modal 'Symbol Properties'
        clk "$DLG_VALUE_X" "$DLG_VALUE_Y"
        k ctrl+a
        typ "$NEWVAL"
        clk "$DLG_OK_X" "$DLG_OK_Y"
        sleep 1
    else
        BULK_NOOP=1
        log "SB: aucune édition groupée en place (rien ne s'ouvre sur sélection multiple)"
        for i in 0 1 2 3 4; do
            edit_one_value "${CAP_X[$i]}" "$CAP_Y"
        done
    fi
    k ctrl+s
    sleep 2.5
    SB_WALL=$(( ($(ms) - HARNESS_T0) / 1000 ))
    if verify_file "$f" 5; then SB_OK=1; else SB_OK=0; fi
    stop_editor
    return 0
}

# ------------------------------------------------------------------------- scénario SC
# 10 annulations consécutives : l'état doit revenir exactement à celui d'avant.
scenario_sc() {
    local f="$WORK/sc.kicad_sch" base="$WORK/sc-baseline.kicad_sch" i
    cp "$FIXTURE" "$f"
    # Canonicalisation : notre fixture est écrite à la main ; KiCad la réécrit dans sa
    # forme canonique au premier enregistrement. On force donc une écriture (petite
    # modification puis annulation puis sauvegarde) pour que le hash de référence porte
    # sur un fichier réellement produit par eeschema, et non sur notre mise en forme.
    launch_editor "$f" || return 1
    edit_one_value "${CAP_X[0]}" "$CAP_Y" || true
    k ctrl+s; sleep 2
    k ctrl+z; sleep 0.6
    k ctrl+s; sleep 2
    stop_editor
    cp "$f" "$base"
    SC_H0=$(sha_of "$base")
    netlist_of "$base" "$WORK/sc-baseline.net" || { log "SC: netlist de référence impossible"; return 1; }
    log "SC: hash de référence $SC_H0"
    # la mesure commence ici : on remet à zéro le journal de gestes et les compteurs
    : >"$ACT"; MODALS=0; MAXWIN=1
    launch_editor "$f" || return 1
    # une modification composite : les 5 valeurs
    clk "${CAP_X[0]}" "$CAP_Y"
    printf '%s\tfrappe\t1\tshift\n' "$(now)" >>"$ACT"
    xdotool keydown shift
    for i in 1 2 3 4; do clk "${CAP_X[$i]}" "$CAP_Y"; done
    xdotool keyup shift
    sleep 0.8
    for i in 0 1 2 3 4; do edit_one_value "${CAP_X[$i]}" "$CAP_Y"; done
    k ctrl+s; sleep 2.5
    SC_H1=$(vdigest "$f"); SC_F1=$(sha_of "$f")
    log "SC: identité après modification $SC_H1 (conteneur $SC_F1)"
    local t0
    t0=$(ms)
    for i in $(seq 1 10); do k ctrl+z; sleep 0.35; done
    SC_WALL=$(( ($(ms) - t0) / 1000 ))
    k ctrl+s; sleep 2.5
    SC_H2=$(sha_of "$f")
    netlist_of "$f" "$WORK/sc-after.net" || true
    stop_editor
    SC_EDIT_TOOK=0; [ "$SC_H1" != "$SC_H0" ] && SC_EDIT_TOOK=1
    SC_EXACT=0;     [ "$SC_H2" = "$SC_H0" ] && SC_EXACT=1
    SC_NO_RESIDUE=0
    [ "$(grep -c "(property \"Value\" \"$NEWVAL\"" "$f")" -eq 0 ] && SC_NO_RESIDUE=1
    SC_VALUES_BACK=0
    if [ "$(grep -c '(property "Value" "100n"' "$f")" -eq 5 ] && \
       [ "$(grep -c '(property "Value" "10k"' "$f")" -eq 5 ]; then
        SC_VALUES_BACK=1
    fi
    SC_NET_SAME=0
    cmp -s "$WORK/sc-baseline.net" "$WORK/sc-after.net" && SC_NET_SAME=1
    log "SC: exact=$SC_EXACT residu=$((1 - SC_NO_RESIDUE)) valeurs_retablies=$SC_VALUES_BACK netlist_identique=$SC_NET_SAME"
    return 0
}

# ------------------------------------------------------------------------- scénario SA
scenario_sa() {
    # Feuille vierge : 20 composants + 30 fils + 4 labels, au clavier autant que possible.
    local f="$WORK/sa.kicad_sch" i x y
    local empty="$ROOT/scripts/fixtures/ergo-sb/vide.kicad_sch"
    [ -f "$empty" ] || { log "SA: squelette vide absent ($empty)"; SA_STATUS=failed; return 1; }
    cp "$empty" "$f"
    launch_editor "$f" || { SA_STATUS=failed; return 1; }
    # 20 composants : a -> nom du symbole -> Entrée -> clic de pose
    for i in $(seq 0 19); do
        x=$((470 + (i % 10) * 55))
        if [ "$i" -lt 10 ]; then y=250; else y=335; fi
        k a
        wait_title 'Choose Symbol' 8 >/dev/null && count_modal 'Choose Symbol'
        sleep 0.8
        if [ "$i" -lt 10 ]; then typ 'Device:C'; else typ 'Device:R'; fi
        sleep 0.8
        k Return
        sleep 0.8
        clk "$x" "$y"
        sleep 0.3
    done
    k Escape
    # 30 fils : w -> clic de départ -> double-clic de fin (le double-clic est le geste qui
    # termine un fil dans eeschema 9 ; un simple clic n'ajoute qu'un coude)
    for i in $(seq 0 29); do
        x=$((470 + (i % 10) * 55))
        y=$((430 + (i / 10) * 40))
        k w
        clk "$x" "$y"
        dblclk $((x + 40)) "$y"
        k Escape
    done
    k Escape
    # 4 labels : l -> clic -> texte -> Entrée -> clic de pose
    local labels=(VCC GND VCC GND)
    for i in 0 1 2 3; do
        x=$((470 + i * 80))
        y=530
        k l
        clk "$x" "$y"
        typ "${labels[$i]}"
        k Return
        clk "$x" $((y + 12))
    done
    k Escape
    k ctrl+s
    sleep 3
    local ncomp nwire nlab
    ncomp=$(grep -c '(lib_id' "$f")
    nwire=$(grep -c '(wire' "$f")
    nlab=$(grep -c '(label "' "$f")
    SA_COMP=$ncomp; SA_WIRE=$nwire; SA_LABEL=$nlab
    SA_WALL=$(( ($(ms) - HARNESS_T0) / 1000 ))
    log "SA: composants=$ncomp/20 fils=$nwire/30 labels=$nlab/4"
    stop_editor
    if [ "$ncomp" -eq 20 ] && [ "$nwire" -eq 30 ] && [ "$nlab" -eq 4 ]; then
        SA_STATUS=converged
    else
        SA_STATUS=partial
    fi
    return 0
}

# ================================================================ cible vikicad
# Tout ce qui suit ne s'execute que pour --target vikicad. Les gestes sont de
# vrais gestes X11 ; l'IPC ne sert qu'a LIRE.

vipc() { "$CLI" connect "$@" 2>/dev/null; }

# La cartographie monde->pixels PUBLIEE par l'editeur (`query view`) : un pilote
# qui mesure des gestes reels ne devine pas les coordonnees, il les demande.
vw2px() { # vw2px <wx> <wy> -> "x y" (pixels globaux)
    python3 - "$VIEWJSON" "$1" "$2" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
wx, wy = float(sys.argv[2]), float(sys.argv[3])
v = d["result"]["view"]
c, ce, ppu = v["canvas"], v["center"], v["pixels_per_mm"]
x = c["x"] + c["w"] / 2.0 + (wx - ce["x"]) * ppu
y = c["y"] + c["h"] / 2.0 - (wy - ce["y"]) * ppu
print(int(round(x)), int(round(y)))
PY
}

# Toute fenetre nommee qui n'existait pas au depart est un MODAL observe (le
# contrat compte une fenetre ouverte, pas un type de dialogue connu d'avance).
BASE_WINDOWS=""
vwatch() {
    local now_list extra
    now_list=$(named_windows)
    local n
    n=$(printf '%s\n' "$now_list" | grep -c . || true)
    [ "$n" -gt "$MAXWIN" ] && MAXWIN=$n
    extra=$(comm -13 <(printf '%s\n' "$BASE_WINDOWS" | sort -u) \
                     <(printf '%s\n' "$now_list" | sort -u) 2>/dev/null | grep -v '^$' || true)
    if [ -n "$extra" ]; then
        count_modal "fenêtre apparue: $(printf '%s' "$extra" | head -1)"
    fi
}

vdrag() { # vdrag x1 y1 x2 y2 — UN geste : appui + deplacement + relachement
    printf '%s\tclic\t1\tdrag:%s,%s->%s,%s\n' "$(now)" "$1" "$2" "$3" "$4" >>"$ACT"
    xdotool mousemove "$1" "$2"; sleep 0.15
    xdotool mousedown 1; sleep 0.2
    local i x y
    for i in 1 2 3 4 5 6; do
        x=$(( $1 + ($3 - $1) * i / 6 ))
        y=$(( $2 + ($4 - $2) * i / 6 ))
        xdotool mousemove "$x" "$y"; sleep 0.06
    done
    sleep 0.15
    xdotool mouseup 1
    sleep 0.25
    vwatch
}

launch_vikicad() { # launch_vikicad <fichier.vkd>
    local f="$1" t=0
    Xvfb "$DISP" -screen 0 1280x720x24 >"$WORK/xvfb.log" 2>&1 &
    XVFB_PID=$!
    sleep 1
    "$BIN" "$f" >"$WORK/vikicad.log" 2>&1 &
    EDIT_PID=$!
    MAIN=""
    while [ "$t" -lt 300 ]; do
        MAIN=$(win_id_by_title 'VikiCAD')
        [ -n "$MAIN" ] && break
        sleep 0.1; t=$((t + 1))
    done
    if [ -z "$MAIN" ]; then
        log "échec: fenêtre VikiCAD absente (voir $WORK/vikicad.log)"
        fail_shot
        stop_editor
        return 1
    fi
    sleep 0.8
    xdotool windowactivate --sync "$MAIN" 2>/dev/null || true
    # le document est chargé quand l'IPC répond ET que la scène a des entités
    t=0
    VIEWJSON=""
    while [ "$t" -lt 150 ]; do
        VIEWJSON=$(vipc query view)
        if printf '%s' "$VIEWJSON" | grep -q '"view"' &&
           printf '%s' "$VIEWJSON" | grep -qv '"count": *0'; then
            break
        fi
        sleep 0.1; t=$((t + 1))
    done
    if ! printf '%s' "$VIEWJSON" | grep -q '"view"'; then
        log "échec: l'IPC ne répond pas (socket $VIKICAD_SOCKET)"
        fail_shot
        stop_editor
        return 1
    fi
    BASE_WINDOWS=$(named_windows)
    MAXWIN=$(printf '%s\n' "$BASE_WINDOWS" | grep -c . || true)
    [ "$MAXWIN" -lt 1 ] && MAXWIN=1
    # curseur hors du dessin, comme la référence : rien à survoler
    xdotool mousemove 640 700; sleep 0.3
    return 0
}

# Les mesures se lisent sur le document ENREGISTRÉ, par notre propre juge.
vprops_json() { # vprops_json <fichier.vkd> -> l'objet JSON des composants
    "$CLI" open "$1" --exec "SCHPROPS JSON" |
        python3 -c 'import json,sys; print(json.load(sys.stdin)["result"]["messages"][-1])'
}
vcount_value() { # vcount_value <fichier> <valeur> -> nombre de composants à cette valeur
    vprops_json "$1" |
        python3 -c 'import json,sys; d=json.loads(sys.stdin.read()); print(sum(1 for c in d["items"] if c["value"]==sys.argv[1]))' "$2"
}
vdigest() { # vdigest <fichier> -> l'IDENTITÉ du document (sha256 canonique)
    "$CLI" query "$1" --digest |
        python3 -c 'import json,sys; print(json.load(sys.stdin)["result"]["digest"])'
}
vnetlist() { # vnetlist <fichier> -> la CONNECTIVITÉ seule (les lignes BOM portent
              # les valeurs : elles changent quand on édite une valeur, et elles
              # ne disent rien de la connectivité)
    "$CLI" open "$1" --exec "NETLIST" |
        python3 -c 'import json,sys; print("\n".join(l for l in json.load(sys.stdin)["result"]["messages"] if not l.startswith("bom")))'
}

# Un geste de sélection : UN glisser en croix (droite -> gauche) sur la rangée des
# 5 condensateurs. La fenêtre publique le dit : "5 composants".
vselect_caps() {
    VIEWJSON=$(vipc query view)
    local ax ay bx by
    read -r ax ay <<<"$(vw2px 95 38)"
    read -r bx by <<<"$(vw2px 12 22)"
    log "SB: glisser-sélection $ax,$ay -> $bx,$by (monde 95,38 -> 12,22)"
    vdrag "$ax" "$ay" "$bx" "$by"
    sleep 0.3
}

# Ce que le PANNEAU montre (lu à la fin : une lecture entre deux gestes serait
# comptée dans l'intervalle mesuré).
vpanel_state() {
    local ui
    ui=$(vipc query ui)
    log "panneau: $(printf '%s' "$ui" |
        python3 -c 'import json,sys
d=json.load(sys.stdin)
rows=d.get("result",{}).get("propRows",[])
print(" | ".join("%s=%s" % (r[0], r[1]) for r in rows if len(r) > 1))')"
}

vscenario_sb() {
    local f="$WORK/sb.vkd"
    "$ROOT/scripts/fixtures/make-ergo-vkd.sh" "$f" || { SB_OK=0; return 1; }
    vnetlist "$f" >"$WORK/sb-before.net"
    log "SB: fixture vikicad -> $f ($(vcount_value "$f" 100n) condensateurs à 100n)"
    launch_vikicad "$f" || { SB_OK=0; return 1; }

    HARNESS_T0=$(ms)
    vselect_caps
    typ "$NEWVAL"          # la valeur tapée EST le geste (le champ a le clavier)
    k Return               # applique aux 5, en UNE transaction
    sleep 0.6
    k ctrl+s               # enregistre
    sleep 1.5
    SB_WALL=$(( ($(ms) - HARNESS_T0) / 1000 ))
    BULK_NOOP=0            # l'édition groupée en place existe : pas de repli modal
    vpanel_state
    stop_editor

    local n
    n=$(vcount_value "$f" "$NEWVAL")
    log "SB: vérification -> $n valeur(s) $NEWVAL (attendu 5)"
    vnetlist "$f" >"$WORK/sb-after.net"
    if [ "$n" -eq 5 ] && cmp -s "$WORK/sb-before.net" "$WORK/sb-after.net"; then
        SB_OK=1
        log "SB: netlist identique à l'avant (les valeurs n'y figurent pas)"
    else
        SB_OK=0
        log "SB: ÉCHEC (valeurs=$n, netlist identique=$(cmp -s "$WORK/sb-before.net" "$WORK/sb-after.net" && echo oui || echo non))"
    fi
    return 0
}

vscenario_sc() {
    local f="$WORK/sc.vkd" i
    "$ROOT/scripts/fixtures/make-ergo-vkd.sh" "$f" || return 1
    # Passe de canonicalisation : notre fichier est déjà écrit par le même
    # enregistreur, mais on enregistre une fois depuis l'éditeur pour que le hash
    # de référence porte sur ce que l'éditeur écrit, pas sur ce que le script écrit.
    launch_vikicad "$f" || return 1
    k ctrl+s; sleep 1.5
    stop_editor
    SC_H0=$(vdigest "$f"); SC_F0=$(sha_of "$f")
    vnetlist "$f" >"$WORK/sc-baseline.net"
    log "SC: identité du document (référence) $SC_H0"
    log "SC: sha256 du conteneur .vkd (référence) $SC_F0"

    : >"$ACT"; MODALS=0; MAXWIN=1      # la mesure commence ici
    launch_vikicad "$f" || return 1
    vselect_caps
    typ "$NEWVAL"
    k Return
    sleep 0.6
    k ctrl+s; sleep 1.5
    SC_H1=$(sha_of "$f")
    log "SC: hash après modification $SC_H1"

    local t0 before_lines
    t0=$(ms)
    before_lines=$(grep -c . "$ACT" || true)
    for i in $(seq 1 10); do k ctrl+z; sleep 0.3; done
    SC_UNDO_GESTURES=$(( $(grep -c . "$ACT" || true) - before_lines ))
    SC_WALL=$(( ($(ms) - t0) / 1000 ))
    k ctrl+s; sleep 1.5
    SC_H2=$(vdigest "$f"); SC_F2=$(sha_of "$f")
    vnetlist "$f" >"$WORK/sc-after.net"
    vpanel_state
    stop_editor
    log "SC: identité après 10 ctrl+z $SC_H2 (conteneur $SC_F2)"
    if [ "$SC_H2" = "$SC_H0" ] && [ "$SC_F2" != "$SC_F0" ]; then
        log "SC: le CONTENEUR .vkd diffère ($SC_F0 -> $SC_F2) alors que le document est identique — le hash de fichier ne dit pas l'état, le digest si"
    fi

    SC_EDIT_TOOK=0; [ "$SC_H1" != "$SC_H0" ] && SC_EDIT_TOOK=1
    SC_EXACT=0;     [ "$SC_H2" = "$SC_H0" ] && SC_EXACT=1
    SC_NO_RESIDUE=0; [ "$(vcount_value "$f" "$NEWVAL")" -eq 0 ] && SC_NO_RESIDUE=1
    SC_VALUES_BACK=0
    if [ "$(vcount_value "$f" 100n)" -eq 5 ] && [ "$(vcount_value "$f" 10k)" -eq 5 ]; then
        SC_VALUES_BACK=1
    fi
    SC_NET_SAME=0
    cmp -s "$WORK/sc-baseline.net" "$WORK/sc-after.net" && SC_NET_SAME=1
    log "SC: exact=$SC_EXACT residu=$((1 - SC_NO_RESIDUE)) valeurs_retablies=$SC_VALUES_BACK netlist_identique=$SC_NET_SAME"
    return 0
}

# SA (feuille vierge au clavier, 20 composants + 30 fils + 4 labels) n'est PAS
# mesuré sur vikicad : la pose au clavier (symbole attaché à la frappe, sans
# dialogue) n'est pas livrée par S3.3 et le harnais n'invente pas de chiffres.
vscenario_sa() {
    SA_STATUS=not_measured
    SA_COMP=0; SA_WIRE=0; SA_LABEL=0; SA_WALL=0
    log "SA: NON MESURÉ sur vikicad — la pose au clavier (symbole attaché à la frappe) n'existe pas encore ; S3.0 §7 interdit de mesurer du vide."
    return 0
}

# ------------------------------------------------------------------------------ rapport
SCEN_RC=0
if [ "$V" -eq 1 ]; then
    case "$SCENARIO" in
        sb) vscenario_sb || SCEN_RC=1 ;;
        sc) vscenario_sc || SCEN_RC=1 ;;
        sa) vscenario_sa ;;
        all) vscenario_sb || SCEN_RC=1; vscenario_sc || SCEN_RC=1; vscenario_sa ;;
        *) echo "scénario inconnu: $SCENARIO" >&2; exit 2 ;;
    esac
else
    case "$SCENARIO" in
        sb) scenario_sb ;;
        sc) scenario_sc ;;
        sa) scenario_sa ;;
        all) scenario_sb; scenario_sc; scenario_sa ;;
        *) echo "scénario inconnu: $SCENARIO" >&2; exit 2 ;;
    esac
fi

SB_WALL=${SB_WALL:-0}; SB_OK=${SB_OK:-0}; BULK_NOOP=${BULK_NOOP:-}
SC_WALL=${SC_WALL:-0}; SC_H0=${SC_H0:-}; SC_H1=${SC_H1:-}; SC_H2=${SC_H2:-}
SC_EXACT=${SC_EXACT:-}; SC_EDIT_TOOK=${SC_EDIT_TOOK:-}; SC_NO_RESIDUE=${SC_NO_RESIDUE:-}
SC_NET_SAME=${SC_NET_SAME:-}; SC_VALUES_BACK=${SC_VALUES_BACK:-}; SA_STATUS=${SA_STATUS:-}
SA_COMP=${SA_COMP:-0}; SA_WIRE=${SA_WIRE:-0}; SA_LABEL=${SA_LABEL:-0}; SA_WALL=${SA_WALL:-0}
export SB_WALL SB_OK BULK_NOOP SC_WALL SC_H0 SC_H1 SC_H2 SC_EXACT SC_EDIT_TOOK
export SC_NO_RESIDUE SC_NET_SAME SC_VALUES_BACK SA_STATUS SA_COMP SA_WIRE SA_LABEL SA_WALL MODALS MAXWIN
export SC_F0 SC_F1 SC_F2 SC_UNDO_GESTURES

python3 - "$ACT" "$OUT" "$TARGET" "$SCENARIO" "$NEWVAL" <<'PY'
import json, os, sys, collections
act, out, target, scenario, newval = sys.argv[1:6]
rows = []
for line in open(act):
    parts = line.rstrip('\n').split('\t')
    if len(parts) < 3:
        continue
    try:
        ts = float(parts[0])
    except ValueError:
        continue
    rows.append((ts, parts[1], int(parts[2]), parts[3] if len(parts) > 3 else ''))
gest = [r for r in rows if r[1] in ('frappe', 'clic')]
counts = collections.Counter()
for _ts, kind, n, _d in gest:
    counts[kind] += n
lat = {}
if len(gest) > 1:
    deltas = sorted((b[0] - a[0]) * 1000.0 for a, b in zip(gest, gest[1:])
                    if 0 <= (b[0] - a[0]) < 60)
    if deltas:
        lat = {"n": len(deltas), "median_ms": round(deltas[len(deltas) // 2], 1),
               "p90_ms": round(deltas[int(len(deltas) * 0.9)], 1), "max_ms": round(deltas[-1], 1)}
span = round(gest[-1][0] - gest[0][0], 2) if gest else 0.0
keys = ('SB_WALL', 'SB_OK', 'BULK_NOOP', 'SC_WALL', 'SC_H0', 'SC_H1', 'SC_H2', 'SC_EXACT',
        'SC_EDIT_TOOK', 'SC_NO_RESIDUE', 'SC_NET_SAME', 'SC_VALUES_BACK', 'SA_STATUS',
        'SA_COMP', 'SA_WIRE', 'SA_LABEL', 'SA_WALL', 'MODALS', 'MAXWIN',
        'SC_F0', 'SC_F1', 'SC_F2', 'SC_UNDO_GESTURES')
env = {k: os.environ.get(k, '') for k in keys}
report = {
    "target": target, "scenario": scenario, "new_value": newval,
    "actions": {"frappes": counts.get('frappe', 0), "clics": counts.get('clic', 0),
                "total": counts.get('frappe', 0) + counts.get('clic', 0)},
    "modals_observed": int(env.get('MODALS') or 0),
    "peak_named_windows": int(env.get('MAXWIN') or 1),
    "latency_between_actions": lat,
    "gestures_span_s": span,
    "measurements": {k: v for k, v in env.items() if v not in ('', 'MODALS', 'MAXWIN')},
    "harness_log": open(os.path.join(out, 'harness.log')).read().splitlines(),
}
json.dump(report, open(os.path.join(out, 'report.json'), 'w'), indent=2, ensure_ascii=False)
print(json.dumps({k: report[k] for k in ('target', 'scenario', 'actions', 'modals_observed',
                                        'latency_between_actions', 'gestures_span_s',
                                        'measurements')}, indent=2, ensure_ascii=False))
PY

# --------------------------------------------------- comparaison ligne à ligne
# Sur la cible vikicad, le rapport porte EN PLUS la comparaison avec les chiffres
# eeschema 9.0.8 mesurés en S3.0 (docs/bench/2026-11-29/). Chaque ligne dit ce qui
# est comparé, la valeur de la référence, la nôtre, et le verdict — un écart
# mesuré, jamais un chiffre arrangé.
if [ "$V" -eq 1 ]; then
python3 - "$OUT" "$SCENARIO" "$ROOT" <<'PY'
import json, os, sys
out, scenario, root = sys.argv[1], sys.argv[2], sys.argv[3]
rep = json.load(open(os.path.join(out, 'report.json')))

def load(name):
    """The S3.0 measurement, as the harness wrote it (never re-typed by hand)."""
    try:
        return json.load(open(os.path.join(root, 'docs/bench/2026-11-29', name)))
    except Exception:
        return None

ref_sb = load('sb-eeschema.json')
ref_sc = load('sc-sa-eeschema.json')
m = rep.get('measurements', {})
rows = []

def add(metric, ref, ours, verdict):
    rows.append({'metric': metric, 'eeschema': ref, 'vikicad': ours, 'verdict': verdict})

if scenario in ('sb', 'all') and m.get('SB_WALL') not in (None, ''):
    a = rep['actions']
    ref_gest = ref_sb['actions']['total'] if ref_sb else 53
    add('SB gestes (total)', ref_gest, a['total'],
        'bat la barre' if a['total'] <= ref_gest else 'au-dessus')
    add('SB dont clics', ref_sb['actions']['clics'] if ref_sb else 20, a['clics'], '—')
    add('SB dont frappes', ref_sb['actions']['frappes'] if ref_sb else 33, a['frappes'], '—')
    ref_mod = ref_sb['modals_observed'] if ref_sb else 5
    add('SB dialogues modaux', ref_mod, rep['modals_observed'],
        'objectif 0 atteint' if rep['modals_observed'] == 0 else 'ÉCART')
    ref_s = ref_sb['gestures_span_s'] if ref_sb else 22.11
    add('SB durée (s, 1er→dernier geste)', ref_s, rep['gestures_span_s'],
        'bat la barre' if rep['gestures_span_s'] <= ref_s else 'plus lent')
    add('SB valeurs finales vérifiées', '5/5', m.get('SB_OK') == '1' and '5/5' or 'ÉCHEC', '—')
    add("SB édition groupée en place", 'non (5 dialogues)', 
        'oui (0 modal)' if m.get('BULK_NOOP') == '0' else 'non', '—')

if scenario in ('sc', 'all') and m.get('SC_H0'):
    ref = ref_sc['measurements'] if ref_sc else {}
    add('SC annulations exactes (identité avant = après)',
        '10/10' if ref.get('SC_EXACT') == '1' else '?',
        '10/10' if m.get('SC_EXACT') == '1' else 'ÉCART',
        'barre atteinte' if m.get('SC_EXACT') == '1' else 'ÉCART')
    add('SC gestes pour les 10 ctrl+z', 10, m.get('SC_UNDO_GESTURES'),
        'un geste par annulation' if m.get('SC_UNDO_GESTURES') == '10' else 'ÉCART')
    add('SC résidu de la valeur éditée', 'aucun' if ref.get('SC_NO_RESIDUE') == '1' else '?',
        'aucun' if m.get('SC_NO_RESIDUE') == '1' else 'RÉSIDU', '—')
    add('SC valeurs d\'origine rétablies', '5+5' if ref.get('SC_VALUES_BACK') == '1' else '?',
        '5+5' if m.get('SC_VALUES_BACK') == '1' else 'ÉCART', '—')
    add('SC netlist identique à l\'avant', 'oui' if ref.get('SC_NET_SAME') == '1' else '?',
        'oui' if m.get('SC_NET_SAME') == '1' else 'NON', '—')
    add('SC identité du document avant / après',
        (ref.get('SC_H0', '') or '')[:12],
        (m.get('SC_H0', '') or '')[:12] + ' / ' + (m.get('SC_H2', '') or '')[:12],
        'identique' if m.get('SC_EXACT') == '1' else 'différent')
    add('SC sha256 du conteneur avant / après (indicatif)',
        (ref.get('SC_H0', '') or '')[:12],
        (m.get('SC_F0', '') or '')[:12] + ' / ' + (m.get('SC_F2', '') or '')[:12],
        'SQLite réécrit ses pages — le document, lui, est identique'
        if m.get('SC_F0') != m.get('SC_F2') else 'identique')

if scenario in ('sa', 'all') and m.get('SA_STATUS'):
    ref = (ref_sc or {}).get('measurements', {})
    add('SA', ref.get('SA_STATUS', 'partial') + ' (' + str(ref.get('SA_WIRE', '?')) + '/30 fils)',
        m.get('SA_STATUS'), 'non mesuré sur vikicad (voir le journal)')

rep['comparison'] = rows
json.dump(rep, open(os.path.join(out, 'report.json'), 'w'), indent=2, ensure_ascii=False)
w = [max(len(str(r['metric'])) for r in rows) if rows else 10, 22, 22, 22]
print('%-*s  %-*s  %-*s  %s' % (w[0], 'métrique', w[1], 'eeschema 9.0.8', w[2], 'vikicad', 'verdict'))
for r in rows:
    print('%-*s  %-*s  %-*s  %s' % (w[0], r['metric'], w[1], r['eeschema'], w[2], r['vikicad'],
                                   r['verdict']))
PY
fi

echo "--- rapport: $OUT/report.json ---"

if [ "$V" -eq 1 ]; then
    exit "$SCEN_RC"
fi
