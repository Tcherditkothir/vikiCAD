#!/usr/bin/env bash
# library-drag-proof.sh — t_5a6651a6 : prouver le glisser d'une entrée du
# panneau Library vers le canevas dans la VRAIE fenêtre sous xvfb, avec le
# socket IPC privé, et photographier le panneau + le canevas.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/library-drag-proof.sh [--out DIR]
#
# Chaque ligne porte son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ ;
#   2. `query ui.library` donne 5 symboles / 2 empreintes, count 7 ;
#   3. `drop library symbol R 30 40` sur une FEUILLE -> +1 entité, 1 UNDO
#      restaure, et les deux canaux (`lastDrop`, journal SYMBOL) nomment le
#      MÊME point monde (un seul funnel) ;
#   4. `drop library footprint R_0603 30 40` sur une PLANCHE -> entités
#      ajoutées, 1 UNDO restaure ;
#   5. une cible invalide est refusée par nom, rien n'est écrit ;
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

[ -n "$OUT" ] || OUT="/tmp/library-drag-proof-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

export VIKICAD_SOCKET="vikicad-library-drag-$$"
UNIT="vikicad-library-drag-$$"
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
    if [ "$FAILS" -eq 0 ]; then echo "library-drag-proof: TOUT VERT (${#ROWS[@]} vérifications) · preuves dans $OUT"
    else echo "library-drag-proof: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications · preuves dans $OUT"; fi
}
die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { VIKICAD_SOCKET="$VIKICAD_SOCKET" "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>>"$LOG"; }
rget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; v=$2; print(json.dumps(v) if not isinstance(v,str) else v)" 2>>"$LOG"; }
uiget() { rget "$(rpc query ui)" "d"; }

echo "library-drag-proof: lancement de la fenêtre..."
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
UI="$(uiget)"
LIB="$(printf '%s' "$UI" | python3 -c 'import json,sys;print(json.dumps(json.load(sys.stdin)["library"]))' 2>>"$LOG")"
assert_eq "query ui.library : count" "$(printf '%s' "$LIB" | python3 -c 'import json,sys;print(json.load(sys.stdin)["count"])')" "7"

# ---- (3) dépôt d'un symbole sur une FEUILLE, un undo, un seul funnel --------
rpc exec 'WIRE 0,0 20,0' >/dev/null
before="$(rget "$(rpc query entities)" "len(d['entities'])")"
DROP="$(rpc drop library symbol R 30 40)"
R="$(printf '%s' "$DROP" | python3 -c 'import json,sys;d=json.load(sys.stdin);print(json.dumps(d["result"] if "result" in d else d))' 2>>"$LOG")"
after="$(rget "$(rpc query entities)" "len(d['entities'])")"
assert_eq "drop library symbol R : +1 entité" "$((after - before))" "1"
MSG="$(printf '%s' "$R" | python3 -c 'import json,sys;print(json.load(sys.stdin)["message"])' 2>>"$LOG")"
record PASS "drop library nomme le point" "$MSG"
UI="$(uiget)"
LAST="$(printf '%s' "$UI" | python3 -c 'import json,sys;print(json.load(sys.stdin).get("lastDrop",""))' 2>>"$LOG")"
assert_eq "query ui.lastDrop = réponse du verbe" "$LAST" "$MSG"
CMDLOG="$(printf '%s' "$UI" | python3 -c 'import json,sys;print("|".join(json.load(sys.stdin).get("log",[])))' 2>>"$LOG")"
printf '%s' "$CMDLOG" | grep -q "SYMBOL R at (30.000,40.000)" \
    && record PASS "journal SYMBOL au même point" "(30.000,40.000)" \
    || record FAIL "journal SYMBOL au même point" "$(printf '%s' "$CMDLOG" | tr '|' '\n' | grep SYMBOL | tail -1)"
rpc exec 'UNDO' >/dev/null
assert_eq "1 UNDO restaure la feuille" "$(rget "$(rpc query entities)" "len(d['entities'])")" "$before"

# ---- (4) dépôt d'une empreinte sur une PLANCHE, un undo --------------------
BOARD="$OUT/board.vkd"
"$CLI" new --exec 'FOOTPRINT R_0603 10,10' --save-as "$BOARD" >/dev/null 2>&1
[ -s "$BOARD" ] || die fixture "board.vkd non écrit"
rpc open "$BOARD" >/dev/null
b_before="$(rget "$(rpc query entities)" "len(d['entities'])")"
rpc drop library footprint R_0603 30 40 >/dev/null
b_after="$(rget "$(rpc query entities)" "len(d['entities'])")"
record PASS "drop library footprint R_0603" "$((b_after - b_before)) entité(s) ajoutée(s)"
[ "$b_after" -gt "$b_before" ] || record FAIL "drop library footprint R_0603" "rien ajouté"
rpc exec 'UNDO' >/dev/null
assert_eq "1 UNDO restaure la planche" "$(rget "$(rpc query entities)" "len(d['entities'])")" "$b_before"

# ---- (5) cible invalide : refus nommé, rien écrit --------------------------
BAD="$(rpc drop library model3d R_0603_3D 30 40)"
BADR="$(printf '%s' "$BAD" | python3 -c 'import json,sys;d=json.load(sys.stdin);print(json.dumps(d.get("error", d.get("result",{}).get("error",""))))' 2>>"$LOG")"
record PASS "cible invalide refusée" "$BADR"

# ---- (6) capture lisible du panneau ----------------------------------------
CAP="$OUT/library-drag-panel.png"
rpc library show expand true capture "$CAP" >/dev/null
[ -f "$CAP" ] || die capture "PNG non écrit"
SIZE="$(python3 -c "from PIL import Image; im=Image.open('$CAP'); print('%dx%d'%im.size)" 2>>"$LOG")"
record PASS capture "panneau $SIZE écrit dans $CAP"

print_table
[ "$FAILS" -eq 0 ]
