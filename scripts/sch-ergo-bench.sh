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
WORK="$OUT/work"
mkdir -p "$WORK"
: >"$OUT/harness.log"

if [ "$TARGET" = "vikicad" ]; then
    BIN="$ROOT/build/debug/gui/vikicad"
    if [ ! -x "$BIN" ]; then
        echo "cible vikicad: binaire absent ($BIN) — construire d'abord" >&2; exit 3
    fi
    echo "cible vikicad: aucun éditeur de schéma (S3 non livré). Scénario non mesurable." >&2
    echo "Le harnais n'invente pas de chiffres : voir docs/SPEC-ergonomie-schema.md §1." >&2
    echo '{"target":"vikicad","status":"not_measurable","reason":"no schematic editor before S3"}' \
        >"$OUT/report.json"
    exit 3
fi

command -v xdotool >/dev/null || { echo "xdotool requis" >&2; exit 3; }
command -v Xvfb   >/dev/null || { echo "Xvfb requis" >&2; exit 3; }
command -v kicad-cli >/dev/null || { echo "kicad-cli requis (juge de l'état final)" >&2; exit 3; }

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
    SC_H1=$(sha_of "$f")
    log "SC: hash après modification $SC_H1"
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

# ------------------------------------------------------------------------------ rapport
case "$SCENARIO" in
    sb) scenario_sb ;;
    sc) scenario_sc ;;
    sa) scenario_sa ;;
    all) scenario_sb; scenario_sc; scenario_sa ;;
    *) echo "scénario inconnu: $SCENARIO" >&2; exit 2 ;;
esac

SB_WALL=${SB_WALL:-0}; SB_OK=${SB_OK:-0}; BULK_NOOP=${BULK_NOOP:-}
SC_WALL=${SC_WALL:-0}; SC_H0=${SC_H0:-}; SC_H1=${SC_H1:-}; SC_H2=${SC_H2:-}
SC_EXACT=${SC_EXACT:-}; SC_EDIT_TOOK=${SC_EDIT_TOOK:-}; SC_NO_RESIDUE=${SC_NO_RESIDUE:-}
SC_NET_SAME=${SC_NET_SAME:-}; SC_VALUES_BACK=${SC_VALUES_BACK:-}; SA_STATUS=${SA_STATUS:-}
SA_COMP=${SA_COMP:-0}; SA_WIRE=${SA_WIRE:-0}; SA_LABEL=${SA_LABEL:-0}; SA_WALL=${SA_WALL:-0}
export SB_WALL SB_OK BULK_NOOP SC_WALL SC_H0 SC_H1 SC_H2 SC_EXACT SC_EDIT_TOOK
export SC_NO_RESIDUE SC_NET_SAME SC_VALUES_BACK SA_STATUS SA_COMP SA_WIRE SA_LABEL SA_WALL MODALS MAXWIN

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
        'SA_COMP', 'SA_WIRE', 'SA_LABEL', 'SA_WALL', 'MODALS', 'MAXWIN')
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

echo "--- rapport: $OUT/report.json ---"
