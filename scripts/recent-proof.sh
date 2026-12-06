#!/usr/bin/env bash
# recent-proof.sh — t_1e902acf : prouver le sous-menu « File > Open recent »
# dans la VRAIE fenêtre sous xvfb, avec des fichiers RÉELS, et photographier le
# sous-menu OUVERT.
#
#   xvfb-run -a env QT_QPA_PLATFORM=xcb scripts/recent-proof.sh [options]
#     --target debug|release   binaire (défaut debug)
#     --out DIR                dossier des preuves (défaut /tmp/recent-proof-<ts>)
#     --keep                   garder le dossier temporaire
#
# Chaque ligne porte son chiffre :
#   1. la fenêtre démarre sur un socket IPC PRIVÉ + un recent.json PRIVÉ ;
#   2. 3 fichiers .vkd RÉELS ouverts, puis RÉOUVERTURE de alpha -> `query recent`
#      donne 3 entrées, alpha EN TÊTE avec count 2 ;
#   3. un fichier DISPARAÎT du disque -> l'entrée est CONSERVÉE, exists:false,
#      et `query ui`.recentMenu la montre GRISÉE « (introuvable) » ;
#   4. `recent show` POP le sous-menu (non-modal) ; deux captures XWD->PNG
#      (menu caché / menu ouvert) diffèrent de > 2000 pixels : le sous-menu est
#      RÉELLEMENT peint à l'écran, pas seulement dans le modèle ;
#   5. `recent clear` remet la liste à zéro (count 0) ;
#   6. capture fenêtre propre (`screenshot ... window`) en artefact lisible.
#
# Dépendances : bash, python3, xdotool, ffmpeg, xwd, systemd --user, Xvfb.

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=debug
OUT=""
KEEP=0

while [ $# -gt 0 ]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --out)    OUT="$2"; shift 2 ;;
        --keep)   KEEP=1; shift ;;
        -h|--help) sed -n '2,26p' "$0"; exit 0 ;;
        *) echo "argument inconnu: $1" >&2; exit 2 ;;
    esac
done

CLI="$ROOT/build/$TARGET/cli/vikicad-cli"
GUI="$ROOT/build/$TARGET/gui/vikicad"
[ -x "$CLI" ] || { echo "absent : $CLI (construire d'abord)" >&2; exit 3; }
[ -x "$GUI" ] || { echo "absent : $GUI (construire d'abord)" >&2; exit 3; }
for t in xdotool ffmpeg xwd python3; do
    command -v "$t" >/dev/null || { echo "$t requis" >&2; exit 3; }
done
[ -n "${DISPLAY:-}" ] || { echo "DISPLAY vide : lancer sous xvfb-run -a env QT_QPA_PLATFORM=xcb" >&2; exit 3; }

[ -n "$OUT" ] || OUT="/tmp/recent-proof-$(date +%Y%m%d-%H%M%S)"
OUT=$(realpath -m -- "$OUT")
mkdir -p "$OUT"
LOG="$OUT/harness.log"
: >"$LOG"

# Socket privé + unité systemd + recent.json privé (plusieurs workers du même
# profil tournent en parallèle : aucun état partagé, ~/.config jamais touché).
export VIKICAD_SOCKET="vikicad-recent-$$"
UNIT="vikicad-recent-$$"
export VIKICAD_RECENT="$OUT/recent.json"
FAILS=0
ROWS=()

cleanup() {
    systemctl --user stop "$UNIT" 2>/dev/null
    systemctl --user reset-failed "$UNIT" 2>/dev/null
    rm -f "/tmp/$VIKICAD_SOCKET"
    if [ "$KEEP" -eq 0 ]; then :; fi
}
trap cleanup EXIT INT TERM

record() { ROWS+=("$1|$2|$3"); [ "$1" = FAIL ] && FAILS=$((FAILS + 1)); return 0; }
assert_eq() { if [ "$2" = "$3" ]; then record PASS "$1" "= $2"; else record FAIL "$1" "attendu '$2', obtenu '$3'"; fi; }
assert_ge() { if python3 -c "import sys; sys.exit(0 if float(sys.argv[1]) >= float(sys.argv[2]) else 1)" "$2" "$3" 2>>"$LOG"; then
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
    if [ "$FAILS" -eq 0 ]; then echo "recent-proof: TOUT VERT (${#ROWS[@]} vérifications) · preuves dans $OUT"
    else echo "recent-proof: $FAILS ÉCHEC(S) sur ${#ROWS[@]} vérifications · preuves dans $OUT"; fi
}

die() { record FAIL "$1" "$2"; print_table; exit 1; }

rpc() { VIKICAD_SOCKET="$VIKICAD_SOCKET" "$CLI" connect "$@" 2>>"$LOG"; }
jget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin); print($2)" 2>>"$LOG"; }
# un "query recent" -> le JSON résultat, compact
recent_json() { rpc query recent; }
rget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; print($2)" 2>>"$LOG"; }
uiget() { printf '%s' "$1" | python3 -c "import json,sys; d=json.load(sys.stdin)['result']; print($2)" 2>>"$LOG"; }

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
' "$1" "$2" 2>>"$LOG"
}

xwd2png() {
    local xwd="$1" png="$2"
    ffmpeg -y -loglevel error -f xwd_pipe -i "$xwd" "$png" 2>>"$LOG"
}

# ---- (1) fixtures : 3 vrais .vkd, noms lisibles ----------------------------
# Les symboles livrés sont de vrais NativeStore SQLite .vkd : les copier donne
# trois documents valides et distincts, sans dépendre d'un import réseau.
cp "$ROOT/share/symbols/R.vkd"     "$OUT/alpha.vkd"
cp "$ROOT/share/symbols/C.vkd"     "$OUT/bravo.vkd"
cp "$ROOT/share/symbols/LED.vkd"   "$OUT/charlie.vkd"
A="$OUT/alpha.vkd"; B="$OUT/bravo.vkd"; C="$OUT/charlie.vkd"
for f in "$A" "$B" "$C"; do
    [ -s "$f" ] || die fixtures "copie .vkd vide : $f"
done
record PASS fixtures "3 .vkd réels ($(stat -c%s "$A")+ octets chacun)"

echo "recent-proof: lancement de la fenêtre ($TARGET)..."
systemctl --user stop "$UNIT" 2>/dev/null
systemctl --user reset-failed "$UNIT" 2>/dev/null
systemd-run --user --unit="$UNIT" --collect \
    --setenv=QT_QPA_PLATFORM=xcb \
    --setenv=VIKICAD_SOCKET="$VIKICAD_SOCKET" \
    --setenv=VIKICAD_RECENT="$VIKICAD_RECENT" \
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
record PASS gui-ping "socket privé, PID $MAINPID, recent.json privé"

WID="$(xdotool search --pid "$MAINPID" 2>/dev/null | head -1)"
[ -n "$WID" ] || die gui-window "aucune fenêtre X pour le PID $MAINPID"
xdotool windowactivate --sync "$WID" 2>>"$LOG" || true
xdotool windowraise "$WID" 2>>"$LOG" || true
record PASS gui-window "fenêtre X $WID activée"

# ---- (2) 3 ouvertures + réouverture de alpha -------------------------------
for f in "$A" "$B" "$C"; do
    ok="$(jget "$(rpc open "$f")" "d.get('ok', d.get('result',{}).get('ok'))")"
    [ "$ok" = "True" ] || record FAIL "open $(basename "$f")" "réponse : $ok"
done
ok="$(jget "$(rpc open "$A")" "d.get('ok', d.get('result',{}).get('ok'))")"
[ "$ok" = "True" ] && record PASS "re-open alpha" "alpha ouvert une 2e fois" \
                   || record FAIL "re-open alpha" "réponse : $ok"

RJ="$(recent_json)"
n="$(rget "$RJ" "d['count']")"
assert_eq "query recent : 3 entrées (pas de doublon)" "$n" "3"
front="$(rget "$RJ" "d['entries'][0]['path']")"
assert_eq "ordre : alpha (réouvert) EN TÊTE" "$front" "$A"
c_alpha="$(rget "$RJ" "[e['count'] for e in d['entries'] if e['path']=='$A'][0]")"
assert_eq "compteur alpha == 2" "$c_alpha" "2"
second="$(rget "$RJ" "d['entries'][1]['path']")"
third="$(rget "$RJ" "d['entries'][2]['path']")"
assert_eq "ordre : charlie en 2e" "$second" "$C"
assert_eq "ordre : bravo en 3e" "$third" "$B"
last_alpha="$(rget "$RJ" "d['entries'][0]['lastUsed']")"
[ -n "$last_alpha" ] && record PASS "lastUsed ISO publié" "$last_alpha" \
                     || record FAIL "lastUsed ISO publié" "vide"

# ---- (3) un fichier disparaît : conservé + grisé (introuvable) -------------
rm -f "$C"
c_exists="$(rget "$(recent_json)" "[e['exists'] for e in d['entries'] if e['path']=='$C'][0]")"
assert_eq "charlie supprimé -> exists:false (jamais retiré)" "$c_exists" "False"
UI="$(rpc query ui)"
grey="$(uiget "$UI" "any(('introuvable' in r['text'] and r['path']=='$C' and not r['enabled']) for r in d['recentMenu'])")"
assert_eq "recentMenu : charlie GRISÉ « (introuvable) »" "$grey" "True"
rows="$(uiget "$UI" "len(d['recentMenu'])")"
assert_ge "recentMenu : lignes (1..9 + sep + Frequent + Clear)" "$rows" "8"

# ---- (4) le sous-menu OUVERT, prouvé par capture XWD -> PNG ----------------
# Capture A : menu caché. On force hide pour partir d'un état connu.
rpc recent hide >/dev/null 2>>"$LOG"
sleep 0.4
xwd -root -silent > "$OUT/hidden.xwd" 2>>"$LOG"
xwd2png "$OUT/hidden.xwd" "$OUT/01-menu-hidden.png"
[ -s "$OUT/01-menu-hidden.png" ] || die cap-hidden "conversion XWD->PNG (hidden) a échoué"

# Capture B : `recent show` POP le vrai sous-menu (non-modal), puis capture.
SHOW="$(rpc recent show)"
vis="$(jget "$SHOW" "d.get('result',d).get('visible')")"
assert_eq "recent show : sous-menu visible" "$vis" "True"
nrows="$(jget "$SHOW" "d.get('result',d).get('rows')")"
assert_ge "recent show : lignes construites" "$nrows" "8"
sleep 0.6
xwd -root -silent > "$OUT/open.xwd" 2>>"$LOG"
xwd2png "$OUT/open.xwd" "$OUT/02-sous-menu-ouvert.png"
[ -s "$OUT/02-sous-menu-ouvert.png" ] || die cap-open "conversion XWD->PNG (open) a échoué"

d="$(pixdiff "$OUT/01-menu-hidden.png" "$OUT/02-sous-menu-ouvert.png")"
assert_ge "le sous-menu OUVERT est PEINT (>2000 px changés)" "$d" "2000"
sz="$(python3 -c "from PIL import Image; im=Image.open('$OUT/02-sous-menu-ouvert.png'); print('%dx%d'%im.size)" 2>>"$LOG")"
record PASS "capture sous-menu ouvert" "$OUT/02-sous-menu-ouvert.png ($sz, $(stat -c%s "$OUT/02-sous-menu-ouvert.png") octets)"

# Capture LISIBLE du widget du menu lui-même (les fichiers, les 1..9,
# « Frequently used », la ligne grisée). L'override-redirect n'étant pas
# composite dans xwd -root sous Xvfb, grab() rend le menu pixel-exact.
SHOT="$(rpc recent shot "$OUT/04-sous-menu-lisible.png")"
shot_ok="$(jget "$SHOT" "d.get('result',d).get('ok')")"
assert_eq "recent shot : menu saisi en PNG" "$shot_ok" "True"
if [ -s "$OUT/04-sous-menu-lisible.png" ]; then
    msz="$(python3 -c "from PIL import Image; im=Image.open('$OUT/04-sous-menu-lisible.png'); print('%dx%d'%im.size)" 2>>"$LOG")"
    record PASS "capture lisible du sous-menu" "$OUT/04-sous-menu-lisible.png ($msz, $(stat -c%s "$OUT/04-sous-menu-lisible.png") octets)"
else
    record FAIL "capture lisible du sous-menu" "fichier vide"
fi
rpc recent show >/dev/null 2>>"$LOG"

# Artefact lisible : la fenêtre entière, via la capture produit.
rpc screenshot "$OUT/03-fenetre.png" window >/dev/null 2>>"$LOG"
[ -s "$OUT/03-fenetre.png" ] && record PASS "capture fenêtre (screenshot window)" \
    "$(stat -c%s "$OUT/03-fenetre.png") octets" \
    || record FAIL "capture fenêtre" "fichier vide"

rpc recent hide >/dev/null 2>>"$LOG"

# ---- (5) remise à zéro depuis le menu, prouvée headless --------------------
CLR="$(rpc recent clear)"
after="$(jget "$CLR" "d.get('result',d).get('count')")"
assert_eq "recent clear : liste vidée (count 0)" "$after" "0"
# Et le fichier sur disque est bien vide (pas seulement en mémoire).
disk="$(python3 -c "import json;print(len(json.load(open('$VIKICAD_RECENT'))['entries']))" 2>>"$LOG")"
assert_eq "recent.json sur disque : 0 entrée" "$disk" "0"

print_table
[ "$FAILS" -eq 0 ] && exit 0 || exit 1
