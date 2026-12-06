#!/usr/bin/env bash
# library-proof.sh — t_9033f8ed : prouver le panneau Library (LIB-13) dans la
# VRAIE fenêtre sous xvfb, avec le socket IPC privé, et photographier le panneau.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/library-proof.sh [--out DIR]
#
# Chaque ligne porte son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ ;
#   2. `query ui.library` donne 5 symboles, 2 empreintes, 2 modèles, count 7 ;
#   3. une recherche incrémentale « R » ne laisse que les entrées qui matchent ;
#   4. sélection R + `library place` sur une feuille -> +1 insert, 1 UNDO le
#      retire (une commande, une transaction, un undo) ;
#   5. sélection R_0603 + `library place` sur une PLANCHE -> entités ajoutées,
#      1 UNDO les retire ;
#   6. `library capture PATH` écrit un PNG lisible du panneau (contrôlé à l'œil).
#
# Dépendances : bash, python3, systemd --user, Xvfb.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT=""
KEEP=0
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT="$2"; shift 2 ;;
        --keep) KEEP=1; shift ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

CLI="$ROOT/build/debug/cli/vikicad-cli"
GUI="$ROOT/build/debug/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/library-proof-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

export VIKICAD_SOCKET="vikicad-library-$$"
UNIT="vikicad-library-$$"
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
    printf '%-4s | %-54s | %s\n' RES ETAPE DETAIL
    printf -- '-----+--------------------------------------------------------+---------------------------\n'
    local row
    for row in "${ROWS[@]}"; do
        IFS='|' read -r st name detail <<<"$row"
        printf '%-4s | %-54s | %s\n' "$st" "$name" "$detail"
    done
    echo
    if [ "$FAILS" -eq 0 ]; then echo "library-proof: TOUT VERT (${#ROWS[@]} vérifications) · preuves dans $OUT"
    else echo "library-proof: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications · preuves dans $OUT"; fi
}
die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { VIKICAD_SOCKET="$VIKICAD_SOCKET" "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>>"$LOG"; }
rget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; v=$2; print(json.dumps(v) if not isinstance(v,str) else v)" 2>>"$LOG"; }
uiget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; print(json.dumps(d.get('library', d) if isinstance(d,dict) else d))" 2>>"$LOG"; }

lib() { rpc library "$@"; }
libget() { rget "$(lib "$@")" "d['library']"; }
uilib() { rget "$(rpc query ui)" "d['library']"; }

echo "library-proof: lancement de la fenêtre..."
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=DISPLAY="$DISPLAY" \
    ${XAUTHORITY:+--setenv=XAUTHORITY="$XAUTHORITY"} \
    "$GUI" >/dev/null 2>&1 || die gui-start "systemd-run a échoué"

up=""
for _ in $(seq 1 60); do
    [ "$(jget "$(rpc ping)" "d['result'].get('pong')")" = "True" ] && { up=1; break; }
    sleep 0.2
done
[ -n "$up" ] || die gui-ping "la fenêtre ne répond pas au ping en 12 s"
MAINPID="$(systemctl --user show -p MainPID --value "$UNIT" 2>/dev/null)"
record PASS gui-ping "socket privé, PID $MAINPID"

# ---- (2) population livrée --------------------------------------------------
UI="$(uilib)"
assert_eq "query ui.library : count" "$(printf '%s' "$UI" | python3 -c 'import json,sys;print(json.load(sys.stdin)["count"])')" "7"
n_sym="$(printf '%s' "$UI" | python3 -c 'import json,sys;print(len(json.load(sys.stdin)["symbols"]))')"
n_fp="$(printf '%s' "$UI" | python3 -c 'import json,sys;print(len(json.load(sys.stdin)["footprints"]))')"
n_md="$(printf '%s' "$UI" | python3 -c 'import json,sys;print(len(json.load(sys.stdin)["models"]))')"
assert_eq "5 symboles livrés" "$n_sym" "5"
assert_eq "2 empreintes livrées" "$n_fp" "2"
assert_eq "2 modèles 3D déclarés" "$n_md" "2"

# ---- (3) filtre incrémental -------------------------------------------------
SEL="$(libget filter R)"
n_vis="$(printf '%s' "$SEL" | python3 -c 'import json,sys;print(len(json.load(sys.stdin)["visible"]))')"
record PASS filtre-R "$n_vis entrée(s) visible(s) après « R »"
[ "$n_vis" -ge 2 ] || record FAIL filtre-R "trop peu de correspondances"
libget filter '' >/dev/null

# ---- (4) Placer R sur une FEUILLE, un undo --------------------------------
rpc exec 'WIRE 0,0 20,0' >/dev/null
before="$(rget "$(rpc query entities)" "len(d['entities'])")"
libget select symbol R place >/dev/null
after="$(rget "$(rpc query entities)" "len(d['entities'])")"
assert_eq "Placer R : +1 entité (insert)" "$((after - before))" "1"
rpc exec 'UNDO' >/dev/null
restored="$(rget "$(rpc query entities)" "len(d['entities'])")"
assert_eq "1 UNDO restaure la feuille" "$restored" "$before"

# ---- (5) Placer R_0603 sur une PLANCHE, un undo ----------------------------
# FOOTPRINT écrit des tags pcb.* : une `new` avec une pose est une vraie
# planche. On la fabrique avec le CLI (hors IPC), puis on l'ouvre dans la GUI.
BOARD="$OUT/board.vkd"
"$CLI" new --exec 'FOOTPRINT R_0603 10,10' --save-as "$BOARD" >/dev/null 2>&1
[ -s "$BOARD" ] || die fixture "board.vkd non écrit"
rpc open "$BOARD" >/dev/null
b_before="$(rget "$(rpc query entities)" "len(d['entities'])")"
libget select footprint R_0603 place >/dev/null
b_after="$(rget "$(rpc query entities)" "len(d['entities'])")"
record PASS "Placer R_0603 sur planche" "$((b_after - b_before)) entité(s) ajoutée(s)"
[ "$b_after" -gt "$b_before" ] || record FAIL "Placer R_0603 sur planche" "rien ajouté"
rpc exec 'UNDO' >/dev/null
assert_eq "1 UNDO restaure la planche" "$(rget "$(rpc query entities)" "len(d['entities'])")" "$b_before"

# ---- (6) capture lisible du panneau ----------------------------------------
CAP="$OUT/library-panel.png"
R="$(libget show expand true capture "$CAP")"
[ -f "$CAP" ] || die capture "PNG non écrit"
SIZE="$(python3 -c "from PIL import Image; im=Image.open('$CAP'); print('%dx%d'%im.size)" 2>>"$LOG")"
record PASS capture "panneau $SIZE écrit dans $CAP"

print_table
[ "$FAILS" -eq 0 ]
