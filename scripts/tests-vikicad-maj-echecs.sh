#!/usr/bin/env bash
# tests-vikicad-maj-echecs.sh — banc des CHEMINS D'ÉCHEC de vikicad-maj.sh.
#
# Le banc de refus git (tests-vikicad-maj.sh) couvre les décisions de la phase 0/1.
# Celui-ci couvre ce qu'une carte praticien rencontre vraiment quand ça casse :
#   build rouge (4) · suite rouge (5) · gui-smoke rouge (6) · preuve muette (7)
#   binaires périmés / arbre non compilé (8) · verrou (9) · socket IPC périmé
#   GUI vivante sous unité systemd (document sauvegardé, relance même nom, inode)
#   GUI vivante hors unité (limite NOMMÉE, jamais tuée).
#
# Aucun cas ne touche le vrai dépôt : chacun monte un dépôt git jetable dans
# $BASE (bare + clone) et injecte ses doublures par les variables VIKICAD_MAJ_*
# documentées dans l'en-tête de vikicad-maj.sh (le banc ne connaît aucun autre chemin) :
#   VIKICAD_MAJ_CLI / _GUI / _TESTS      les trois binaires
#   VIKICAD_MAJ_BUILD_CMD / _NINJA_DRY   compilation et « étapes en attente », via bash -c
#   VIKICAD_MAJ_SMOKE_CMD                gui-smoke, via bash -c
#   VIKICAD_MAJ_LOCK / _SOCKET / _REFS   verrou, socket sondé, racine des kits Altium
# Les deux cas GUI utilisent les
# VRAIS binaires (CLI + GUI) sous un Xvfb scopé : c'est la seule façon de
# prouver la sauvegarde IPC, la relance sous le même nom d'unité et l'inode.
#
# USAGE
#   scripts/tests-vikicad-maj-echecs.sh [--maj PATH] [--no-gui] [--keep]
#     --maj PATH   script testé (défaut : scripts/vikicad-maj.sh du dépôt)
#     --no-gui     saute les deux cas GUI (machine sans session systemd/Xvfb)
#     --keep       garde $BASE (dépôts, rapports, logs) et affiche son chemin
#                  (les cas GUI copient le binaire vikicad — 131 Mo — puis le suppriment :
#                   /tmp est un tmpfs ici, la copie ne doit pas survivre au cas)
#
# CODES DE SORTIE : 0 = tous les cas PASS · 1 = au moins un FAIL · 2 = usage
set -uo pipefail

MAJ=""; NO_GUI=0; KEEP=0
while (( $# )); do
    case "$1" in
        --maj)     MAJ="${2:?--maj exige un chemin}"; shift ;;
        --no-gui)  NO_GUI=1 ;;
        --keep)    KEEP=1 ;;
        -h|--help) sed -n '2,/^set -uo/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *)         echo "tests-vikicad-maj-echecs: option inconnue: $1" >&2; exit 2 ;;
    esac
    shift
done
[[ -n "$MAJ" ]] || MAJ="$(cd "$(dirname "$0")" && pwd)/vikicad-maj.sh"
[[ -f "$MAJ" ]] || { echo "tests-vikicad-maj-echecs: script introuvable: $MAJ" >&2; exit 2; }
MAJ="$(readlink -f "$MAJ")"

BASE="$(mktemp -d /tmp/vikicad-maj-echecs.XXXXXX)"
PASS=0; FAIL=0; SKIP=0; ROWS=()
ok()   { ROWS+=("PASS|$1|$2"); PASS=$((PASS+1)); }
ko()   { ROWS+=("FAIL|$1|$2"); FAIL=$((FAIL+1)); }
skip() { ROWS+=("SKIP|$1|$2"); SKIP=$((SKIP+1)); }
note() { printf '  · %s\n' "$*"; }

# /tmp est un tmpfs sur cette machine : la copie du binaire GUI (131 Mo) ne doit pas
# survivre au cas, sinon chaque passe du banc mange de la RAM. drop_gui_copy est appelé
# au début de chaque cas (une seule copie vit à la fois) et à la sortie.
GUI_COPY=""
drop_gui_copy() {
    [[ -n "$GUI_COPY" ]] && rm -f "$GUI_COPY" "$GUI_COPY.neuf"
    GUI_COPY=""
}

# Binaires RÉELS des cas GUI : build/debug du dépôt qui contient ce script
# (surchargeables par VIKICAD_REAL_CLI / VIKICAD_REAL_GUI).
SELF_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SELF_DIR/.." 2>/dev/null && pwd)"
REAL_CLI="${VIKICAD_REAL_CLI:-$ROOT_DIR/build/debug/cli/vikicad-cli}"
REAL_GUI="${VIKICAD_REAL_GUI:-$ROOT_DIR/build/debug/gui/vikicad}"
[[ -e "$REAL_CLI" ]] && REAL_CLI="$(readlink -f "$REAL_CLI")"
[[ -e "$REAL_GUI" ]] && REAL_GUI="$(readlink -f "$REAL_GUI")"

# --------------------------------------------------------------- dépôt jetable --
# new_repo NOM -> monte $BASE/NOM/{origin.git,repo} ; repo sur main, propre, à jour,
# sources datées d'il y a 2 h (les doublures créées ensuite sont donc plus récentes,
# ce qui met la phase 5 « fraîcheur des binaires » au vert).
new_repo() {
    local d="$BASE/$1"
    mkdir -p "$d"
    git init -q --bare --initial-branch=main "$d/origin.git" 2>/dev/null
    git init -q --initial-branch=main "$d/repo" 2>/dev/null
    (
        cd "$d/repo" || exit 1
        git config user.email banc@example.invalid
        git config user.name Banc
        mkdir -p core build/debug/cli build/debug/gui build/debug/tests
        printf 'int f() { return 0; }\n' > core/f.cpp
        printf 'cmake_minimum_required(VERSION 3.22)\nproject(banc CXX)\n' > CMakeLists.txt
        touch -d '2 hours ago' core/f.cpp CMakeLists.txt
        git add -A && git commit -qm "c1 initial"
        git remote add origin "$d/origin.git"
        git push -q -u origin main
    ) || { echo "banc: impossible de monter le dépôt jetable $d" >&2; exit 2; }
    printf '%s' "$d"
}

# Doublures : un fichier par comportement, nommé pour se lire dans le rapport.
mk_cli() { # chemin ok|ko|muet|vides
    local p="$1" mode="$2"
    case "$mode" in
        ok)    cat > "$p" <<'SH'
#!/usr/bin/env bash
printf '%s\n' '{"ok":true,"result":{"messages":["volume=12000.0 mm3, 6 faces, 12 aretes"]}}'
SH
        ;;
        ko)    cat > "$p" <<'SH'
#!/usr/bin/env bash
printf '%s\n' '{"ok":false,"error":{"code":"E_BOOM","message":"la commande a refuse"}}'
SH
        ;;
        muet)  cat > "$p" <<'SH'
#!/usr/bin/env bash
printf '%s\n' '{"ok":true,"result":{"messages":[]}}'
SH
        ;;
        vides) cat > "$p" <<'SH'
#!/usr/bin/env bash
printf '%s\n' 'pas du json du tout'
SH
        ;;
    esac
    chmod +x "$p"
}
mk_tests() { # chemin vert|rouge|saute
    local p="$1" mode="$2"
    case "$mode" in
        vert)  cat > "$p" <<'SH'
#!/usr/bin/env bash
echo 'test cases: 3 | 3 passed | 0 skipped | 0 failed'
echo 'assertions: 9 | 9 passed'
SH
        ;;
        rouge) cat > "$p" <<'SH'
#!/usr/bin/env bash
echo 'test cases: 3 | 1 passed | 2 failed'
echo 'assertions: 9 | 7 passed | 2 failed'
echo 'FAILED - geometrie.extrude (2 cas)'
exit 1
SH
        ;;
        saute) cat > "$p" <<'SH'
#!/usr/bin/env bash
echo 'test cases: 3 | 1 passed | 2 skipped | 0 failed'
echo 'assertions: 9 | 9 passed'
SH
        ;;
    esac
    chmod +x "$p"
}
mk_smoke() { # chemin vert|rouge
    local p="$1" mode="$2"
    case "$mode" in
        vert) cat > "$p" <<'SH'
#!/usr/bin/env bash
echo 'PASS | build | binaries up to date'
echo 'PASS | gui-ping | IPC socket answering'
echo 'gui-smoke: 2 PASS, 0 FAIL'
SH
        ;;
        rouge) cat > "$p" <<'SH'
#!/usr/bin/env bash
echo 'PASS | build | binaries up to date'
echo 'FAIL | gui-ping | GUI did not answer ping within 10 s'
echo 'gui-smoke: 1 PASS, 1 FAIL'
exit 1
SH
        ;;
    esac
    chmod +x "$p"
}
mk_build() { # chemin ok|rouge
    local p="$1" mode="$2"
    case "$mode" in
        ok)    printf '#!/usr/bin/env bash\nexit 0\n' > "$p" ;;
        rouge) cat > "$p" <<'SH'
#!/usr/bin/env bash
echo 'error: core/f.cpp:1:1: boom' >&2
echo 'ninja: build stopped: subcommand failed.' >&2
exit 1
SH
        ;;
    esac
    chmod +x "$p"
}

# prepare NOM -> CASE=$BASE/NOM, dépôt + doublures vertes + variables exportées.
# Chaque cas a son verrou, son socket et sa racine de kits : aucun état partagé.
CASE=""
prepare() {
    drop_gui_copy
    CASE="$(new_repo "$1")"
    mk_cli    "$CASE/repo/build/debug/cli/vikicad-cli"  ok
    mk_tests  "$CASE/repo/build/debug/tests/vikicad-tests" vert
    mk_build  "$CASE/repo/build/debug/gui/vikicad" ok          # doublure GUI (jamais lancée)
    mk_build  "$CASE/faux-build.sh"  ok
    mk_smoke  "$CASE/faux-smoke.sh"  vert
    export VIKICAD_MAJ_CLI="$CASE/repo/build/debug/cli/vikicad-cli"
    export VIKICAD_MAJ_GUI="$CASE/repo/build/debug/gui/vikicad"
    export VIKICAD_MAJ_TESTS="$CASE/repo/build/debug/tests/vikicad-tests"
    export VIKICAD_MAJ_BUILD_CMD="$CASE/faux-build.sh"
    export VIKICAD_MAJ_NINJA_DRY="true"
    export VIKICAD_MAJ_SMOKE_CMD="$CASE/faux-smoke.sh"
    export VIKICAD_MAJ_LOCK="$BASE/verrou.$1"
    export VIKICAD_MAJ_SOCKET="$BASE/socket-inexistant.$1"
    export VIKICAD_MAJ_REFS="$BASE/kits-absents"
    export TEST_TIMEOUT=60 SMOKE_TIMEOUT=60 PROOF_TIMEOUT=60
}

# run NOM [ARGS...] -> RC + $RAPPORT ; stdout du script dans $BASE/NOM.out
# --repo pointe TOUJOURS le dépôt jetable du cas courant (jamais le vrai).
run() {
    local nom="$1"; shift
    RAPPORT="$BASE/$nom.txt"
    "$MAJ" --repo "$CASE/repo" --report "$RAPPORT" "$@" > "$BASE/$nom.out" 2>&1
    RC=$?
}

# verifie NOM RC_ATTENDU MOTIF... : rc exact ET chaque motif présent dans le rapport
verifie() {
    local nom="$1" want="$2"; shift 2
    local manque="" m
    [[ "$RC" == "$want" ]] || { ko "$nom" "rc=$RC (attendu $want) — voir $RAPPORT"; return; }
    for m in "$@"; do grep -qF -- "$m" "$RAPPORT" || manque+=" « $m » ABSENT"; done
    if [[ -z "$manque" ]]; then
        ok "$nom" "rc=$RC, rapport: $(grep -cF -- '' "$RAPPORT") ligne(s), motifs présents"
    else
        ko "$nom" "rc=$RC ok, mais$manque"
    fi
}

printf 'banc des chemins d échec — script testé : %s\n' "$MAJ"
printf 'dépôts jetables : %s\n\n' "$BASE"

# ============================================================== 1. nominal ====
prepare nominal
run nominal
verifie "nominal: passe complète verte" 0 \
    "VERDICT: OK (rc=0)" \
    "test cases   : 3 | 3 passé(s) | 0 sauté(s) | 0 échoué(s)" \
    "gui-smoke    : rc=0 — 2 PASS, 0 FAIL, 0 SKIP (total 2)" \
    "OK  [défaut] RECT 40x30 x EXTRUDE 10" \
    "fraîcheur     : les trois binaires sont postérieurs à" \
    "preuves      : 1 ok, 0 ko"

# ================================================= 2. suite verte avec sauts ===
prepare sautes
mk_tests "$CASE/repo/build/debug/tests/vikicad-tests" saute
run sautes
verifie "suite verte, cas sautés: limite nommée" 0 \
    "VERDICT: OK (rc=0)" \
    "LIMITE: 2 cas de test SAUTÉS — kits Altium de référence absents"

# ============================================================ 3. build rouge ===
prepare build-rouge
mk_build "$CASE/faux-build.sh" rouge
run build-rouge
verifie "build rouge: rc=4" 4 \
    "VERDICT: BUILD ROUGE (rc=4)" \
    "build rouge (rc=1, 1 error)" \
    "error: core/f.cpp:1:1: boom"
grep -q 'SUITE\|gui-smoke' "$RAPPORT" && ko "build rouge: arrêt avant la suite" "le rapport contient une phase ultérieure" \
    || ok "build rouge: arrêt avant la suite" "aucune phase 3/4 dans le rapport"

# ============================================================ 4. suite rouge ===
prepare suite-rouge
mk_tests "$CASE/repo/build/debug/tests/vikicad-tests" rouge
run suite-rouge
verifie "suite rouge: rc=5" 5 \
    "VERDICT: SUITE ROUGE (rc=5)" \
    "test cases   : 3 | 1 passé(s) | 0 sauté(s) | 2 échoué(s)" \
    "suite rouge (rc=1, 2 cas en échec)" \
    "FAILED - geometrie.extrude"
grep -q 'gui-smoke    : rc=' "$RAPPORT" && ko "suite rouge: arrêt avant gui-smoke" "gui-smoke a tourné" \
    || ok "suite rouge: arrêt avant gui-smoke" "aucune phase 4 dans le rapport"

# ========================================================= 5. gui-smoke rouge ===
prepare smoke-rouge
mk_smoke "$CASE/faux-smoke.sh" rouge
run smoke-rouge
verifie "gui-smoke rouge: rc=6" 6 \
    "VERDICT: GUI-SMOKE ROUGE (rc=6)" \
    "gui-smoke    : rc=1 — 1 PASS, 1 FAIL, 0 SKIP (total 2)" \
    "gui-smoke rouge (rc=1, 1 FAIL)" \
    "FAIL | gui-ping | GUI did not answer ping within 10 s"
grep -q 'PREUVES MÉTIER' "$RAPPORT" && ko "gui-smoke rouge: arrêt avant preuves" "les preuves ont tourné" \
    || ok "gui-smoke rouge: arrêt avant preuves" "aucune phase 7 dans le rapport"

# ======================================================== 6. preuve muette =====
prepare preuve-ko
mk_cli "$CASE/repo/build/debug/cli/vikicad-cli" ko
run preuve-ko
verifie "preuve muette (ok=false): rc=7" 7 \
    "VERDICT: PREUVE MUETTE (rc=7)" \
    "ok=false E_BOOM" \
    "preuve métier par défaut muette (géométrie)"

prepare preuve-vide
mk_cli "$CASE/repo/build/debug/cli/vikicad-cli" muet
run preuve-vide
verifie "preuve muette (aucun message): rc=7" 7 \
    "VERDICT: PREUVE MUETTE (rc=7)" \
    "ok=true mais aucune ligne de messages"

prepare preuve-non-json
mk_cli "$CASE/repo/build/debug/cli/vikicad-cli" vides
run preuve-non-json
verifie "preuve muette (sortie non JSON): rc=7" 7 \
    "VERDICT: PREUVE MUETTE (rc=7)" \
    "sortie illisible"

# ==================================================== 7. binaires périmés =====
prepare binaires-perimes
sleep 1                                             # mtime strictement postérieur (résolution 1 s)
touch "$CASE/repo/core/f.cpp"                       # source plus récente que les doublures
run binaires-perimes
verifie "binaires périmés: rc=8" 8 \
    "VERDICT: BINAIRES PÉRIMÉS (rc=8)" \
    "binaire(s) ANTÉRIEUR(S) à la source la plus récente" \
    "repo/core/f.cpp) :"

prepare binaires-absents
rm -f "$CASE/repo/build/debug/cli/vikicad-cli"
run binaires-absents
verifie "binaires absents: rc=8" 8 \
    "VERDICT: BINAIRES PÉRIMÉS (rc=8)" \
    "binaires absents"

prepare verify-en-retard
export VIKICAD_MAJ_NINJA_DRY="printf '[1/3] Building CXX object core/CMakeFiles/core.dir/f.cpp.o\n[2/3] Linking CXX static library libcore.a\n'"
run verify-en-retard --verify
verifie "arbre non compilé (--verify): rc=8" 8 \
    "VERDICT: BINAIRES PÉRIMÉS (rc=8)" \
    "l'arbre n'est pas compilé à jour — 2 étape(s) en attente"
export VIKICAD_MAJ_NINJA_DRY="true"

# ==================================================== 8. socket IPC périmé =====
prepare socket-complet
SOCK="$BASE/socket-perime.complet"
: > "$SOCK"                                          # fichier sans écouteur, aucune GUI
export VIKICAD_MAJ_SOCKET="$SOCK"
run socket-complet
if [[ "$RC" == 0 ]] && grep -qF "périmé (aucun propriétaire) — supprimé" "$RAPPORT" && [[ ! -e "$SOCK" ]]; then
    ok "socket périmé (mode complet): détecté et supprimé" "rc=0, $SOCK absent après le run"
else
    ko "socket périmé (mode complet): détecté et supprimé" "rc=$RC, fichier $([[ -e "$SOCK" ]] && echo ENCORE LÀ || echo supprimé)"
fi

prepare socket-verify
SOCK="$BASE/socket-perime.verify"
: > "$SOCK"
export VIKICAD_MAJ_SOCKET="$SOCK"
run socket-verify --verify
if [[ "$RC" == 0 ]] && grep -qF "LIMITE: socket IPC périmé $SOCK (propriétaire absent) — laissé en --verify" "$RAPPORT" && [[ -e "$SOCK" ]]; then
    ok "socket périmé (--verify): signalé, conservé" "rc=0, limite nommée, fichier intact"
else
    ko "socket périmé (--verify): signalé, conservé" "rc=$RC, fichier $([[ -e "$SOCK" ]] && echo intact || echo SUPPRIMÉ)"
fi

# ============================================================ 9. verrou =======
prepare verrou
flock "$BASE/verrou.verrou" sleep 4 & HOLDER=$!
sleep 0.3
run verrou --verify --lock-wait 1
kill "$HOLDER" 2>/dev/null; wait "$HOLDER" 2>/dev/null
verifie "verrou tenu: rc=9" 9 \
    "un autre vikicad-maj.sh tient"

# ================================================= 10. --no-smoke nommé =======
prepare sans-smoke
run sans-smoke --no-smoke
verifie "--no-smoke: limite nommée, jamais silencieuse" 0 \
    "VERDICT: OK (rc=0)" \
    "LIMITE: gui-smoke sauté à la demande (--no-smoke)"

# ================================================================ 11. GUI =====
# Ces deux cas lancent les VRAIS binaires sous un Xvfb scopé : sans eux, la
# sauvegarde IPC, la relance sous le même nom d'unité et la comparaison d'inode
# ne sont prouvées par rien (constat de la carte parente).
gui_ready() {
    [[ -x "$REAL_CLI" && -x "$REAL_GUI" ]] || { echo "binaires réels absents ($REAL_CLI / $REAL_GUI)"; return 1; }
    command -v systemd-run >/dev/null || { echo "systemd-run absent"; return 1; }
    command -v Xvfb >/dev/null || { echo "Xvfb absent"; return 1; }
    systemctl --user show-environment >/dev/null 2>&1 \
        || { echo "session systemd --user indisponible"; return 1; }
    return 0
}
XUNIT="vikicad-xvfb-echecs"; GUNIT="vikicad-gui-echecs"
XVFB_STARTED=0; GUI_UNIT_STARTED=0; GUI_MANUAL_PID=""
cleanup_gui() {
    drop_gui_copy
    [[ -n "$GUI_MANUAL_PID" ]] && kill "$GUI_MANUAL_PID" 2>/dev/null
    (( GUI_UNIT_STARTED )) && systemctl --user stop "$GUNIT" 2>/dev/null
    (( XVFB_STARTED )) && systemctl --user stop "$XUNIT" 2>/dev/null
    return 0
}
trap 'cleanup_gui' EXIT

ping_gui() { # socket -> 0 si la GUI répond
    VIKICAD_SOCKET="$1" timeout 5 "$REAL_CLI" connect ping 2>/dev/null | grep -q '"pong":true'
}

if (( NO_GUI )); then
    skip "GUI sous unité: sauvegarde IPC + relance même nom + inode" "--no-gui"
    skip "GUI hors unité: limite nommée, jamais tuée" "--no-gui"
elif ! gui_ready >"$BASE/gui-ready.log" 2>&1; then
    skip "GUI sous unité: sauvegarde IPC + relance même nom + inode" "$(cat "$BASE/gui-ready.log")"
    skip "GUI hors unité: limite nommée, jamais tuée" "$(cat "$BASE/gui-ready.log")"
else
    DISP=$(( 80 + (RANDOM % 40) ))
    while [[ -e "/tmp/.X11-unix/X$DISP" ]]; do DISP=$(( DISP + 1 )); done
    systemd-run --user --unit="$XUNIT" --collect Xvfb ":$DISP" -screen 0 1280x800x24 >/dev/null 2>&1 \
        && XVFB_STARTED=1
    for _ in $(seq 1 50); do [[ -e "/tmp/.X11-unix/X$DISP" ]] && break; sleep 0.1; done

    # ---- 11a. GUI vivante DANS une unité : snapshot, relance même nom, inode ----
    # Le script ne relance que si l'image chargée n'est plus celle du chemin courant :
    # on reproduit donc un VRAI rebuild — copie du binaire, démarrage, puis remplacement
    # atomique du fichier : l'image du processus devient « (deleted) » (inode A) tandis
    # que le chemin porte un inode neuf (B). Aucun binaire du dépôt n'est touché.
    prepare gui-unite
    PGUI="$CASE/repo/build/debug/gui/vikicad"
    GUI_COPY="$PGUI"
    cp "$REAL_GUI" "$PGUI"
    SOCK="vikicad-echecs-$$-a"
    export VIKICAD_MAJ_CLI="$REAL_CLI" VIKICAD_MAJ_GUI="$PGUI"
    export VIKICAD_MAJ_SOCKET="$BASE/socket-inexistant.gui-unite"
    systemctl --user stop "$GUNIT" 2>/dev/null
    systemctl --user reset-failed "$GUNIT" 2>/dev/null
    systemd-run --user --unit="$GUNIT" --collect \
        --setenv=QT_QPA_PLATFORM=xcb --setenv=VIKICAD_SOCKET="$SOCK" \
        --setenv=DISPLAY=":$DISP" "$PGUI" >"$BASE/gui-unite-start.log" 2>&1 \
        && GUI_UNIT_STARTED=1
    UP=0
    for _ in $(seq 1 100); do ping_gui "$SOCK" && { UP=1; break; }; sleep 0.2; done
    OLD_PID="$(systemctl --user show -p MainPID --value "$GUNIT" 2>/dev/null)"
    OLD_INODE="$(stat -Lc %i "/proc/$OLD_PID/exe" 2>/dev/null)"
    if (( ! UP )) || [[ -z "$OLD_PID" || "$OLD_PID" == 0 ]]; then
        skip "GUI sous unité: sauvegarde IPC + relance même nom + inode" \
             "GUI réelle non démarrée sous $GUNIT (voir $BASE/gui-unite-start.log)"
    else
        cp "$REAL_GUI" "$PGUI.neuf" && chmod +x "$PGUI.neuf" && mv -f "$PGUI.neuf" "$PGUI"
        FILE_INODE="$(stat -c %i "$PGUI")"
        run gui-unite
        NEW_PID="$(systemctl --user show -p MainPID --value "$GUNIT" 2>/dev/null)"
        NEW_INODE="$(stat -Lc %i "/proc/$NEW_PID/exe" 2>/dev/null)"
        SNAP="$(grep 'document de la GUI sauvegardé' "$RAPPORT" | sed -n 's/.*sauvegardé : \(.*\.vkd\).*/\1/p' | head -1)"
        verifie "GUI sous unité: relance et rapport" 0 \
            "VERDICT: OK (rc=0)" \
            "GUI vivante : PID $OLD_PID" \
            "document de la GUI sauvegardé : $SNAP" \
            "unité $GUNIT.service relancée : MainPID $NEW_PID" \
            "image chargée = binaire courant (inode $FILE_INODE)"
        if [[ -n "$SNAP" && -s "$SNAP" ]] \
           && VIKICAD_SOCKET= timeout 60 "$REAL_CLI" open "$SNAP" --exec DESCRIBE 2>/dev/null | grep -q '"ok":true'; then
            ok "GUI sous unité: document sauvegardé par IPC est relisible" "$SNAP, $(stat -c '%s o' "$SNAP"), open DESCRIBE ok=true"
        else
            ko "GUI sous unité: document sauvegardé par IPC est relisible" "snapshot « ${SNAP:-<aucun>} » absent, vide ou illisible"
        fi
        if [[ -n "$NEW_PID" && "$NEW_PID" != "$OLD_PID" && "$NEW_INODE" == "$FILE_INODE" && "$OLD_INODE" != "$FILE_INODE" ]] \
           && [[ "$(systemctl --user is-active "$GUNIT" 2>/dev/null)" == active ]] && ping_gui "$SOCK"; then
            ok "GUI sous unité: même nom relancé, PID neuf, inode du binaire courant" \
               "PID $OLD_PID -> $NEW_PID, inode remplacé $OLD_INODE -> $FILE_INODE, socket répond"
        else
            ko "GUI sous unité: même nom relancé, PID neuf, inode du binaire courant" \
               "PID $OLD_PID -> ${NEW_PID:-?}, inodes image=${NEW_INODE:-?} fichier=$FILE_INODE (avant $OLD_INODE), actif=$(systemctl --user is-active "$GUNIT" 2>/dev/null)"
        fi
        [[ -n "$SNAP" ]] && rm -f "$SNAP"
        systemctl --user stop "$GUNIT" 2>/dev/null; GUI_UNIT_STARTED=0
        rm -f "/tmp/$SOCK"
    fi

    # ---- 11b. GUI vivante HORS unité systemd : limite nommée, jamais tuée -----
    prepare gui-hors-unite
    PGUI="$CASE/repo/build/debug/gui/vikicad"
    GUI_COPY="$PGUI"
    cp "$REAL_GUI" "$PGUI"
    SOCK="vikicad-echecs-$$-b"
    export VIKICAD_MAJ_CLI="$REAL_CLI" VIKICAD_MAJ_GUI="$PGUI"
    export VIKICAD_MAJ_SOCKET="$BASE/socket-inexistant.gui-hors-unite"
    env QT_QPA_PLATFORM=xcb DISPLAY=":$DISP" VIKICAD_SOCKET="$SOCK" "$PGUI" \
        >"$BASE/gui-hors-unite-start.log" 2>&1 &
    GUI_MANUAL_PID=$!
    UP=0
    for _ in $(seq 1 100); do ping_gui "$SOCK" && { UP=1; break; }; sleep 0.2; done
    if (( ! UP )); then
        skip "GUI hors unité: limite nommée, jamais tuée" "GUI réelle non démarrée à la main (voir $BASE/gui-hors-unite-start.log)"
    else
        MAN_INODE_BEFORE="$(stat -Lc %i "/proc/$GUI_MANUAL_PID/exe" 2>/dev/null)"
        cp "$REAL_GUI" "$PGUI.neuf" && chmod +x "$PGUI.neuf" && mv -f "$PGUI.neuf" "$PGUI"
        run gui-hors-unite
        MAN_INODE_AFTER="$(stat -Lc %i "/proc/$GUI_MANUAL_PID/exe" 2>/dev/null)"
        SNAP="$(grep 'document de la GUI sauvegardé' "$RAPPORT" | sed -n 's/.*sauvegardé : \(.*\.vkd\).*/\1/p' | head -1)"
        verifie "GUI hors unité: limite nommée" 0 \
            "VERDICT: OK (rc=0)" \
            "document de la GUI sauvegardé : $SNAP" \
            "GUI PID $GUI_MANUAL_PID lancée HORS unité systemd : non tuée"
        if kill -0 "$GUI_MANUAL_PID" 2>/dev/null && [[ -n "$MAN_INODE_BEFORE" && "$MAN_INODE_BEFORE" == "$MAN_INODE_AFTER" ]] && ping_gui "$SOCK"; then
            ok "GUI hors unité: jamais tuée, même image, socket vivant" "PID $GUI_MANUAL_PID vivant, inode $MAN_INODE_AFTER"
        else
            ko "GUI hors unité: jamais tuée, même image, socket vivant" "PID $GUI_MANUAL_PID $(kill -0 "$GUI_MANUAL_PID" 2>/dev/null && echo vivant || echo MORT)"
        fi
        [[ -n "$SNAP" ]] && rm -f "$SNAP"
        kill "$GUI_MANUAL_PID" 2>/dev/null; GUI_MANUAL_PID=""
        rm -f "/tmp/$SOCK"
    fi
fi

# ================================================================ rapport ======
echo
printf '%-4s | %-62s | %s\n' RES CAS DETAIL
printf -- '-----+----------------------------------------------------------------+----------------------------\n'
for r in "${ROWS[@]}"; do
    IFS='|' read -r st n d <<<"$r"
    printf '%-4s | %-62s | %s\n' "$st" "$n" "$d"
done
echo
echo "tests-vikicad-maj-echecs: $PASS PASS, $FAIL FAIL, $SKIP SKIP (script $MAJ)"
if (( KEEP )); then echo "preuves conservées : $BASE"; else echo "preuves (rapports/logs) : $BASE"; fi
[[ "$FAIL" -eq 0 ]]
