#!/usr/bin/env bash
# vikicad-maj.sh — mise à jour reproductible d'un clone vikiCAD, en UNE invocation :
# pull -> build -> suite unitaire -> gui-smoke -> fraîcheur des binaires -> preuve métier -> rapport.
#
# Remplace la dizaine de commandes improvisées d'une passe « mise à jour + vérification » par
# une séquence unique, idempotente, qui laisse un rapport texte + JSON dans /tmp. Le script est
# GÉNÉRIQUE : il part du clone où il vit, tourne sur n'importe quelle machine, et REFUSE (sans
# jamais rien détruire) dès que l'état n'est pas prouvable. Mesuré de bout en bout le
# 2026-11-30 : 784 cas de test / 748 passés / 36 sautés, gui-smoke 402 PASS / 4 SKIP, passe
# complète rc=0 en 2 min 47 s, --verify rc=0 en 4,7 s.
#
# USAGE
#   scripts/vikicad-maj.sh                  # passe complète sur le clone où vit ce script
#   scripts/vikicad-maj.sh --verify         # mode VÉRIFICATION : aucune mutation (fetch en lecture
#                                           #   seule ; refuse si le clone est en retard ou non compilé)
#   scripts/vikicad-maj.sh --verify --with-tests --with-smoke
#   scripts/vikicad-maj.sh --proof "PCBINDEX => net\(s\)" --doc /chemin/board.PcbDoc
#
# BANC DE NON-RÉGRESSION : scripts/tests-vikicad-maj.sh (9 vérifications sur dépôts jetables)
#
# OPTIONS
#   --verify            mode vérification (aucune mutation git, aucun rebuild, pas de gui-smoke)
#   --offline           ne pas faire de `git fetch` (réseau absent)
#   --no-smoke          sauter gui-smoke (limite NOMMÉE dans le rapport ; jamais silencieux)
#   --with-smoke        forcer gui-smoke en mode --verify
#   --with-tests        forcer la suite unitaire en mode --verify
#   --no-default-proof  sauter la preuve métier par défaut (géométrie : volume 12000 mm3)
#   --proof "CMD"       preuve métier supplémentaire, répétable ; exécutée en `open DOC --exec CMD`
#   --proof "CMD => REGEX"   variante : une ligne de `messages` doit correspondre à REGEX
#   --doc PATH          document des preuves --proof (AUCUN défaut : le script n'embarque aucun
#                       document d'essai ; --proof sans --doc = erreur d'usage, rc=2)
#   --repo PATH         dépôt (défaut : la racine du clone qui contient ce script)
#   --report PATH       rapport texte (défaut /tmp/vikicad-maj-AAAAMMJJ-HHMMSS.txt)
#   --accept-rewrite    amont réécrit SANS preuve par reflog : accepte le reset --keep après
#                       branche de secours (par défaut, un doute = refus, rien n'est touché)
#   --no-relaunch       ne pas relancer une GUI qui tournait (elle garde son image supprimée)
#   --lock-wait SEC     attente du verrou (défaut 1800) : jamais deux passes en parallèle
#   -h | --help         cette aide
#
# DÉPENDANCES (toutes vérifiées par `need` AVANT la moindre action ; absente = rc=2, nommée)
#   toujours        : git, cmake, ninja, python3, stat, flock, timeout (coreutils)
#   gui-smoke seul  : xvfb-run (donc inutile en --verify et en --no-smoke)
#   si présentes    : ss (sonde de socket périmé), systemctl/systemd-run (relance de GUI)
#   Les binaires attendus sont build/debug/{cli/vikicad-cli,gui/vikicad,tests/vikicad-tests}.
#
# ENV
#   VIKICAD_REPO         clone à mettre à jour (prime sur la déduction par emplacement)
#   VIKICAD_MAJ_LOCK     fichier de verrou (défaut /tmp/vikicad-maj.lock)
#   VIKICAD_MAJ_SOCKET   socket IPC sondé pour la péremption (défaut /tmp/vikicad)
#   TEST_TIMEOUT / SMOKE_TIMEOUT / PROOF_TIMEOUT   délais par phase, en secondes
#
# BANC DE TESTS — points d'injection (scripts/tests-vikicad-maj-echecs.sh)
#   Aucun chemin de binaire n'est en dur pour l'appelant qui les fixe : le banc joue
#   chaque code de sortie (4, 5, 6, 7, 8, 9) et la relance de GUI sans toucher au vrai
#   dépôt, sans lancer le vrai binaire, et sans recompiler. Défaut entre parenthèses.
#   VIKICAD_MAJ_BUILD_DIR   répertoire de compilation    ($REPO/build/debug)
#   VIKICAD_MAJ_CLI         binaire de la CLI            ($BUILD_DIR/cli/vikicad-cli)
#   VIKICAD_MAJ_GUI         binaire de la GUI            ($BUILD_DIR/gui/vikicad)
#   VIKICAD_MAJ_TESTS       binaire de la suite unitaire ($BUILD_DIR/tests/vikicad-tests)
#   VIKICAD_MAJ_BUILD_CMD   compilation, via bash -c     (cmake --build "$BUILD_DIR" --parallel N)
#   VIKICAD_MAJ_NINJA_DRY   étapes en attente, bash -c   (ninja -C "$BUILD_DIR" -n)
#   VIKICAD_MAJ_SMOKE_CMD   gui-smoke, via bash -c       (xvfb-run … bash scripts/gui-smoke.sh)
#   VIKICAD_MAJ_REFS        racine des kits de référence ($HOME/computer)
#
# CODES DE SORTIE
#   0 OK · 2 usage ou dépendance absente · 3 état git refusé (commits non poussés, arbre sale,
#   fetch KO, en retard en --verify) · 4 build rouge · 5 suite rouge · 6 gui-smoke rouge
#   7 preuve métier muette · 8 binaires périmés / arbre non compilé · 9 verrou tenu
#
# PIÈGES ENCODÉS (mesurés sur la machine d'origine, 2026-11-30)
#   * `vikicad-cli --version` nomme la version du projet + le SHA compilé (dérivés du CMake
#     depuis t_84c86f43), mais il ne DATE pas la build : la preuve de fraîcheur reste la
#     DATE des trois binaires (et l'inode de l'image chargée par la GUI).
#   * amont réécrit -> `fatal: Not possible to fast-forward` : branche de secours
#     horodatée AVANT tout `reset --keep`, et comparaison des fichiers non suivis
#     (nom, taille, mtime) avant/après.
#   * kits Altium de référence absents (~/computer/pcbdoc-ref, ~/computer/sch-ref) :
#     des cas de test et des phases gui-smoke SAUTENT — comptés et nommés, jamais verts.
#   * aucun document témoin fourni : seule la preuve GÉOMÉTRIE est jouée, et le rapport
#     le dit en LIMITE — un run sans --doc ne prouve rien sur un format métier.
#   * socket IPC périmé (/tmp/vikicad sans propriétaire à l'écoute) : détecté, et
#     supprimé seulement s'il n'y a aucune GUI vivante pour le tenir.
#   * GUI vivante qui garde son image supprimée : son document est sauvegardé par IPC
#     dans /tmp/<rapport>-gui<PID>.vkd, puis l'unité systemd est relancée sous le MÊME
#     nom et les MÊMES variables ; une GUI lancée hors unité systemd n'est jamais tuée.
#   * unité ET socket de gui-smoke : le harnais les scope par PID ($$) ; on ne fixe
#     jamais de nom ici, sinon deux runs se marchent dessus.
#   * `pgrep -f vikicad` attrape la ligne de commande du shell appelant : on lit
#     /proc/<pid>/exe, jamais un motif de ligne de commande.
set -uo pipefail

# ---------------------------------------------------------------- réglages --
# Le clone par défaut est celui qui CONTIENT ce script (scripts/..). Le chemin du script est
# résolu à travers les liens symboliques : installé en `ln -s <clone>/scripts/vikicad-maj.sh
# ~/.local/bin/`, il désigne encore le clone, donc un `git pull` met aussi l'outil à jour.
# Installé par COPIE hors d'un clone, il refuse en nommant --repo / VIKICAD_REPO : jamais un
# chemin de home codé en dur, jamais un dépôt deviné.
SELF="$(readlink -f "${BASH_SOURCE[0]}" 2>/dev/null || printf '%s' "${BASH_SOURCE[0]}")"
REPO_DEFAULT="$(cd "$(dirname "$SELF")/.." && pwd)"
[[ -n "${VIKICAD_REPO:-}" ]] && REPO_DEFAULT="$VIKICAD_REPO"
DOC_DEFAULT=""               # aucun document témoin livré avec le dépôt
STALE_SOCKET="${VIKICAD_MAJ_SOCKET:-/tmp/vikicad}"
TEST_TIMEOUT="${TEST_TIMEOUT:-2700}"
SMOKE_TIMEOUT="${SMOKE_TIMEOUT:-5400}"
PROOF_TIMEOUT="${PROOF_TIMEOUT:-600}"

REPO="$REPO_DEFAULT"
MODE="full"                 # full | verify
DO_FETCH=1
DO_SMOKE="auto"             # auto | yes | no
DO_TESTS="auto"             # auto | yes
DEFAULT_PROOF=1
RELAUNCH=1
ACCEPT_REWRITE=0
LOCK_WAIT=1800
PROOFS=()
DOC="$DOC_DEFAULT"
REPORT=""
TS="$(date +%Y%m%d-%H%M%S)"
START_HUMAN="$(date '+%Y-%m-%dT%H:%M:%S%:z')"

# Aide : tout l'en-tête depuis la ligne 2 jusqu'à la section PIÈGES (exclue), sans numéros
# de ligne codés en dur (un en-tête qu'on édite ne doit pas casser l'aide).
usage() {
    awk 'NR > 1 && /^# PIÈGES ENCODÉS/ { exit } NR > 1 && /^#/ { sub(/^# ?/, ""); print }' \
        "${BASH_SOURCE[0]}"
    exit 0
}

while (( $# )); do
    case "$1" in
        --verify)           MODE="verify" ;;
        --offline)          DO_FETCH=0 ;;
        --no-smoke)         DO_SMOKE="no" ;;
        --with-smoke)       DO_SMOKE="yes" ;;
        --with-tests)       DO_TESTS="yes" ;;
        --no-default-proof) DEFAULT_PROOF=0 ;;
        --no-relaunch)      RELAUNCH=0 ;;
        --accept-rewrite)   ACCEPT_REWRITE=1 ;;
        --proof)            PROOFS+=("${2:?--proof exige une valeur}"); shift ;;
        --doc)              DOC="${2:?--doc exige un chemin}"; shift ;;
        --repo)             REPO="${2:?--repo exige un chemin}"; shift ;;
        --report)           REPORT="${2:?--report exige un chemin}"; shift ;;
        --lock-wait)        LOCK_WAIT="${2:?--lock-wait exige un nombre}"; shift ;;
        -h|--help)          usage ;;
        *)                  echo "vikicad-maj: option inconnue: $1" >&2; exit 2 ;;
    esac
    shift
done

# --proof sans --doc : erreur d'usage, AVANT la moindre action (le dépôt ne livre aucun
# document témoin : un board Altium de référence n'a pas sa place dans le code source).
if (( ${#PROOFS[@]} )) && [[ -z "$DOC" ]]; then
    echo "vikicad-maj: --proof exige --doc PATH (aucun document témoin par défaut)" >&2
    exit 2
fi
if ! [[ "$LOCK_WAIT" =~ ^[0-9]+$ ]]; then
    echo "vikicad-maj: --lock-wait attend un nombre de secondes, reçu: $LOCK_WAIT" >&2
    exit 2
fi
DOC="${DOC/#\~/$HOME}"

BUILD_DIR="${VIKICAD_MAJ_BUILD_DIR:-$REPO/build/debug}"
CLI="${VIKICAD_MAJ_CLI:-$BUILD_DIR/cli/vikicad-cli}"
GUI_BIN="${VIKICAD_MAJ_GUI:-$BUILD_DIR/gui/vikicad}"
TESTS_BIN="${VIKICAD_MAJ_TESTS:-$BUILD_DIR/tests/vikicad-tests}"
[[ -n "$REPORT" ]] || REPORT="/tmp/vikicad-maj-$TS.txt"
JSON_REPORT="${REPORT%.txt}.json"
TMP="$(mktemp -d "/tmp/vikicad-maj-$TS.XXXXXX")"

# ------------------------------------------------------------------ sortie --
# Tout ce que le script décide va à la fois sur stdout et dans le rapport.
log() { printf '%s\n' "$*" | tee -a "$REPORT"; }
raw() { printf '%s\n' "$*"; }
sec() { log ""; log "=================================================================="; log "$*"; log "=================================================================="; }
note() { log "   $*"; }

LIMITS=()
limit() { LIMITS+=("$*"); log "   LIMITE: $*"; }

FAILED_REASON=""
fail() { FAILED_REASON="$1"; log "   ÉCHEC: $1"; }

# État mesuré (rapport + JSON pour les cartes appelantes).
SHA_BEFORE=""; SHA_AFTER=""; UPSTREAM=""; BEHIND=0; AHEAD=0; PULL_KIND="none"
BACKUP_BRANCH=""; UNTRACKED_BEFORE=0; UNTRACKED_AFTER=0; UNTRACKED_DELTA=0
BUILD_RC=""; BUILD_NOWORK=""; BUILD_ERRORS=""; BUILD_WARNINGS=""; PENDING_STEPS=""
TESTS_RC=""; TC_TOTAL=""; TC_PASS=""; TC_SKIP=""; TC_FAIL=""; AS_TOTAL=""; AS_PASS=""
SMOKE_RC=""; SMOKE_TOTAL=""; SMOKE_PASS=""; SMOKE_FAIL=""; SMOKE_SKIP=""; SMOKE_VERDICT=""
PROOF_OK=0; PROOF_FAIL=0
GUI_SEEN=0; GUI_RELAUNCHED=0; GUI_SNAPSHOT=""
BIN_CLI_MTIME=""; BIN_GUI_MTIME=""; BIN_TESTS_MTIME=""; NEWEST_SRC=""; NEWEST_SRC_FILE=""
STALE_SOCKET_STATE=""

need() { command -v "$1" >/dev/null 2>&1 || { echo "vikicad-maj: commande requise absente: $1" >&2; exit 2; }; }

emit_json() {
    local verdict="$1" code="$2" limits_json proofs_json
    limits_json="$(printf '%s\n' "${LIMITS[@]:-}" | python3 -c 'import json,sys;print(json.dumps([l for l in sys.stdin.read().split("\n") if l.strip()]))')"
    python3 - "$JSON_REPORT" <<EOF
import json,sys
d = {
  "report": "$REPORT", "json": "$JSON_REPORT", "logs_dir": "$TMP",
  "machine": "$(hostname)", "started": "$START_HUMAN", "mode": "$MODE",
  "repo": "$REPO", "verdict": "$verdict", "exit_code": $code,
  "failed_reason": "$FAILED_REASON",
  "git": {"sha_before": "$SHA_BEFORE", "sha_after": "$(git -C "$REPO" rev-parse HEAD 2>/dev/null)",
          "upstream": "$UPSTREAM", "behind": ${BEHIND:-0}, "ahead": ${AHEAD:-0},
          "pull": "$PULL_KIND", "backup_branch": "$BACKUP_BRANCH",
          "accepted_rewrite": $ACCEPT_REWRITE,
          "untracked_before": ${UNTRACKED_BEFORE:-0}, "untracked_after": ${UNTRACKED_AFTER:-0},
          "untracked_delta": ${UNTRACKED_DELTA:-0}},
  "bins": {"cli": "$BIN_CLI_MTIME", "gui": "$BIN_GUI_MTIME", "tests": "$BIN_TESTS_MTIME",
           "newest_source": "$NEWEST_SRC", "newest_source_file": "$NEWEST_SRC_FILE"},
  "build": {"rc": "$BUILD_RC", "nowork": "$BUILD_NOWORK", "errors": "$BUILD_ERRORS",
            "warnings": "$BUILD_WARNINGS", "pending_steps": "$PENDING_STEPS"},
  "tests": {"rc": "$TESTS_RC", "cases": "$TC_TOTAL", "passed": "$TC_PASS",
            "skipped": "$TC_SKIP", "failed": "$TC_FAIL",
            "assertions": "$AS_TOTAL", "assertions_passed": "$AS_PASS"},
  "smoke": {"rc": "$SMOKE_RC", "checks": "$SMOKE_TOTAL", "pass": "$SMOKE_PASS",
            "fail": "$SMOKE_FAIL", "skip": "$SMOKE_SKIP", "verdict": "$SMOKE_VERDICT"},
  "proofs": {"ok": $PROOF_OK, "failed": $PROOF_FAIL},
  "gui": {"seen": $GUI_SEEN, "relaunched": $GUI_RELAUNCHED, "snapshot": "$GUI_SNAPSHOT",
          "stale_socket": "$STALE_SOCKET_STATE"},
  "limits": $limits_json,
}
json.dump(d, open(sys.argv[1], "w"), indent=1, ensure_ascii=False)
EOF
}

finish() { # code verdict
    local code="$1" verdict
    case "$code" in
        0) verdict="OK" ;;
        2) verdict="USAGE" ;;
        3) verdict="REFUS" ;;
        4) verdict="BUILD ROUGE" ;;
        5) verdict="SUITE ROUGE" ;;
        6) verdict="GUI-SMOKE ROUGE" ;;
        7) verdict="PREUVE MUETTE" ;;
        8) verdict="BINAIRES PÉRIMÉS" ;;
        *) verdict="ÉCHEC" ;;
    esac
    sec "VERDICT: $verdict (rc=$code)"
    log "rapport texte : $REPORT"
    log "rapport JSON  : $JSON_REPORT"
    log "logs bruts    : $TMP"
    emit_json "$verdict" "$code" 2>/dev/null || log "   (JSON non écrit)"
    raw ""
    raw "vikicad-maj: $verdict (rc=$code) — $REPORT"
    exit "$code"
}

# --------------------------------------------------------------- utilitaires --
untracked_snapshot() { # nom taille mtime de chaque fichier non suivi (hors ignorés)
    # `git -C` rend des chemins RELATIFS au dépôt : stat doit donc tourner DANS le
    # dépôt, sinon il échoue sur chaque chemin et le fichier sort vide (mesuré
    # 2026-11-30 : comparaison vide/vide = faux « identiques »).
    ( cd "$REPO" && git ls-files --others --exclude-standard -z 2>/dev/null \
        | sort -z | xargs -0 -r stat -c '%n %s %Y' 2>/dev/null )
}

newest_source() {
    find "$REPO" -path "$REPO/build" -prune -o -path "$REPO/.git" -prune -o -type f \
         \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' -o -name '*.ui' \
            -o -name 'CMakeLists.txt' -o -name '*.cmake' \) \
         -printf '%T@ %p\n' 2>/dev/null | sort -n | tail -1
}

# Commandes de phase : injectables par le banc, sinon les commandes réelles.
build_cmd() { # compilation
    if [[ -n "${VIKICAD_MAJ_BUILD_CMD:-}" ]]; then bash -c "$VIKICAD_MAJ_BUILD_CMD"
    else cmake --build "$BUILD_DIR" --parallel "$(nproc)"; fi
}
ninja_dry() { # étapes en attente (mode --verify)
    if [[ -n "${VIKICAD_MAJ_NINJA_DRY:-}" ]]; then bash -c "$VIKICAD_MAJ_NINJA_DRY"
    else ninja -C "$BUILD_DIR" -n; fi
}
smoke_cmd() { # gui-smoke (le scoping socket/unité par $$ du harnais reste le vrai)
    if [[ -n "${VIKICAD_MAJ_SMOKE_CMD:-}" ]]; then bash -c "$VIKICAD_MAJ_SMOKE_CMD"
    else
        ( cd "$REPO" && unset VIKICAD_SOCKET VIKICAD_SMOKE_UNIT VIKICAD_GUI_UNIT \
            && timeout "$SMOKE_TIMEOUT" xvfb-run -a env QT_QPA_PLATFORM=xcb \
                 bash scripts/gui-smoke.sh )
    fi
}

field_num() { # ligne, mot-clé -> nombre du champ qui contient le mot-clé
    printf '%s' "$1" | tr '|' '\n' | grep -i -- "$2" | grep -o '[0-9]\+' | head -1
}

json_proof_check() { # fichier JSON du CLI [regex] -> 0 si la preuve répond
    python3 - "$1" "${2:-}" <<'PY'
import json, re, sys
path, rx = sys.argv[1], sys.argv[2]
try:
    d = json.load(open(path))
except Exception as exc:                       # sortie non-JSON = preuve muette
    print("sortie illisible: %s" % exc); sys.exit(1)
if not d.get("ok"):
    err = d.get("error") or {}
    print("ok=false %s: %s" % (err.get("code"), (err.get("message") or "")[:500])); sys.exit(1)
msgs = [str(m) for m in (d.get("result", {}).get("messages") or [])]
if not msgs:
    print("ok=true mais aucune ligne de messages: la commande n'a rien fait"); sys.exit(1)
joined = "\n".join(msgs)
if rx and not re.search(rx, joined):
    print("aucune ligne ne correspond à /%s/ (reçu: %s)" % (rx, msgs[0][:200])); sys.exit(1)
print(msgs[0][:220])
PY
}

exec_pid() { # PID d'un binaire vikicad donné, lu par /proc/PID/exe (jamais pgrep -f)
    local want p exe
    want="$(readlink -f "$1" 2>/dev/null || printf '%s' "$1")"
    for p in /proc/[0-9]*; do
        exe="$(readlink -f "$p/exe" 2>/dev/null)" || continue
        exe="${exe% (deleted)}"
        [[ "$exe" == "$want" ]] && printf '%s\n' "${p#/proc/}"
    done
}

proc_env() { # pid NAME
    tr '\0' '\n' < "/proc/$1/environ" 2>/dev/null | sed -n "s/^$2=//p" | head -1
}

unit_of_pid() { # pid -> nom d'unité systemd (silence si aucune)
    local pid="$1" u mp
    while read -r u; do
        [[ -z "$u" ]] && continue
        mp="$(systemctl --user show -p MainPID --value "$u" 2>/dev/null)"
        [[ "$mp" == "$pid" ]] && { printf '%s' "$u"; return 0; }
    done < <(systemctl --user list-units --all --plain --no-legend 'vikicad*' 2>/dev/null | awk '{print $1}')
    return 1
}

# ==========================================================================
# 0. Pré-vol : dépôt, branche, état git, verrou, GUI vivante, socket périmé
# ==========================================================================
mkdir -p "$(dirname "$REPORT")" 2>/dev/null
: > "$REPORT"
log "vikiCAD — mise à jour reproductible (vikicad-maj.sh)"
log "machine      : $(hostname)   démarré: $START_HUMAN"
log "dépôt        : $REPO"
log "mode         : $MODE$([[ $MODE == verify ]] && echo ' (aucune mutation)')"
log "rapport      : $REPORT"

# Dépendances : liste FERMÉE, publiée dans l'en-tête, vérifiée AVANT toute action. Une
# dépendance absente sort en 2 en la nommant — jamais au milieu d'une passe, jamais un
# rapport à moitié écrit qui laisserait croire à un échec de build.
SMOKE_PLANNED=0
if [[ "$DO_SMOKE" == "yes" ]] || { [[ "$DO_SMOKE" == "auto" ]] && [[ "$MODE" != "verify" ]]; }; then
    SMOKE_PLANNED=1
fi
need git; need python3; need stat; need flock; need timeout
# cmake/ninja et xvfb-run ne sont exigés que si la phase n'est pas INJECTÉE (banc de tests).
if [[ -z "${VIKICAD_MAJ_BUILD_CMD:-}" ]]; then need cmake; need ninja; fi
(( SMOKE_PLANNED )) && [[ -z "${VIKICAD_MAJ_SMOKE_CMD:-}" ]] && need xvfb-run
[[ -d "$REPO/.git" ]] || {
    printf '%s\n' "vikicad-maj: pas un dépôt git: $REPO" >&2
    printf '%s\n' "        script installé hors d'un clone ? passer --repo PATH ou régler VIKICAD_REPO" >&2
    exit 2
}
OPT_MISSING=""
for t in ss systemctl systemd-run; do
    command -v "$t" >/dev/null 2>&1 || OPT_MISSING+=" $t"
done
if (( SMOKE_PLANNED )); then
    note "dépendances  : git cmake ninja python3 stat flock timeout xvfb-run — présentes"
else
    note "dépendances  : git cmake ninja python3 stat flock timeout — présentes (xvfb-run non requis)"
fi
if [[ -n "$OPT_MISSING" ]]; then
    limit "outils optionnels absents:$OPT_MISSING — socket périmé et relance de GUI non gérés dans ce run"
fi

# Verrou : deux passes peuvent tomber en même temps, la machine n'a qu'un build et
# qu'un Xvfb confortable.
LOCK="${VIKICAD_MAJ_LOCK:-/tmp/vikicad-maj.lock}"
exec 9>"$LOCK"
if ! flock -w "$LOCK_WAIT" 9; then
    sec "VERROU"
    log "un autre vikicad-maj.sh tient $LOCK depuis plus de ${LOCK_WAIT}s — rien fait."
    FAILED_REASON="verrou tenu par un autre run"
    finish 9
fi
log "verrou       : $LOCK (tenu par PID $$)"

sec "0. ÉTAT DE DÉPART"
BRANCH="$(git -C "$REPO" rev-parse --abbrev-ref HEAD 2>/dev/null)"
SHA_BEFORE="$(git -C "$REPO" rev-parse HEAD 2>/dev/null)"
UPSTREAM_REF="$(git -C "$REPO" rev-parse --abbrev-ref --symbolic-full-name '@{u}' 2>/dev/null)"
note "branche     : $BRANCH"
note "HEAD        : $SHA_BEFORE"
note "amont       : ${UPSTREAM_REF:-<non configuré>}"

if [[ "$BRANCH" != "main" ]]; then
    log "REFUS: la branche courante est '$BRANCH', pas 'main'."
    log "       La doctrine Lex travaille dans main (pas de worktree) ; refus avant toute action."
    FAILED_REASON="branche courante '$BRANCH' != main"
    finish 3
fi
if [[ -z "$UPSTREAM_REF" ]]; then
    log "REFUS: aucune branche amont (git branch --set-upstream-to=origin/main main)."
    FAILED_REASON="amont non configuré"
    finish 3
fi

UNPUSHED_LIST="$(git -C "$REPO" log --oneline @{u}..HEAD 2>/dev/null)"
UNPUSHED_N="$(git -C "$REPO" rev-list --count @{u}..HEAD 2>/dev/null)"
if [[ "${UNPUSHED_N:-0}" -gt 0 && "$ACCEPT_REWRITE" -eq 0 ]]; then
    log "REFUS: $UNPUSHED_N commit(s) local(aux) non poussé(s) — le script ne réécrit jamais"
    log "       du travail non publié, et ne peut pas certifier une build sur un état privé."
    log "       Pousser d'abord (git push origin main), puis relancer."
    printf '%s\n' "$UNPUSHED_LIST" | sed 's/^/         /' | tee -a "$REPORT"
    FAILED_REASON="$UNPUSHED_N commit(s) local(aux) non poussé(s)"
    finish 3
elif [[ "${UNPUSHED_N:-0}" -gt 0 ]]; then
    note "non poussés: $UNPUSHED_N — accepté(s) par --accept-rewrite (branche de secours avant tout reset)"
    limit "--accept-rewrite : $UNPUSHED_N commit(s) d'avance quitteront main (récupérables par vivi/maj-backup-…)"
else
    note "non poussés: 0"
fi

TRACKED_DIRTY="$(git -C "$REPO" status --porcelain --untracked-files=no 2>/dev/null)"
if [[ -n "$TRACKED_DIRTY" ]]; then
    log "REFUS: des fichiers SUIVIS sont modifiés/non validés — un pull ou un reset"
    log "       les écraserait ou échouerait à mi-chemin. Commiter/pousser d'abord:"
    printf '%s\n' "$TRACKED_DIRTY" | sed 's/^/         /' | tee -a "$REPORT"
    FAILED_REASON="arbre de travail sale (fichiers suivis modifiés)"
    finish 3
fi
note "arbre suivi  : propre"

UNTRACKED_BEFORE_N="$(git -C "$REPO" ls-files --others --exclude-standard 2>/dev/null | wc -l)"
UNTRACKED_BEFORE="$UNTRACKED_BEFORE_N"
note "non suivis  : $UNTRACKED_BEFORE_N fichier(s) à préserver"
untracked_snapshot > "$TMP/untracked-before.txt"
if [[ "$(wc -l < "$TMP/untracked-before.txt")" -ne "$UNTRACKED_BEFORE_N" ]]; then
    log "ÉCHEC: instantané des fichiers non suivis incomplet ($(wc -l < "$TMP/untracked-before.txt") lu(s) / $UNTRACKED_BEFORE_N annoncé(s))."
    FAILED_REASON="instantané des non-suivis incomplet — intégrité non prouvable"
    finish 3
fi
note "instantané    : $(wc -l < "$TMP/untracked-before.txt") ligne(s) nom+taille+mtime"

# GUI vivante AVANT le build : c'est elle qui garde son image supprimée après.
GUI_PIDS="$(exec_pid "$GUI_BIN")"
if [[ -n "$GUI_PIDS" ]]; then
    GUI_SEEN=1
    note "GUI vivante : PID $(echo $GUI_PIDS) (image sur le point d'être remplacée)"
else
    note "GUI vivante : aucune"
fi

# Socket par défaut périmé : personne n'écoute et aucune GUI n'est en vie.
if [[ -e "$STALE_SOCKET" ]]; then
    if [[ -n "$GUI_PIDS" ]] || ss -xl 2>/dev/null | grep -qF "$STALE_SOCKET"; then
        STALE_SOCKET_STATE="présent et détenu (laissé)"
        note "socket       : $STALE_SOCKET présent et détenu — laissé"
    elif [[ "$MODE" == "verify" ]]; then
        STALE_SOCKET_STATE="périmé (signalé, non supprimé en --verify)"
        limit "socket IPC périmé $STALE_SOCKET (propriétaire absent) — laissé en --verify"
    else
        rm -f "$STALE_SOCKET" && STALE_SOCKET_STATE="périmé, supprimé"
        note "socket       : $STALE_SOCKET périmé (aucun propriétaire) — supprimé"
    fi
else
    STALE_SOCKET_STATE="absent"
fi

# ==========================================================================
# 1. Synchronisation git
# ==========================================================================
sec "1. SYNCHRONISATION GIT"
if (( DO_FETCH )); then
    if ! git -C "$REPO" fetch --prune origin > "$TMP/fetch.log" 2>&1; then
        log "REFUS: git fetch a échoué (voir $TMP/fetch.log) :"
        sed 's/^/         /' "$TMP/fetch.log" | tail -5 | tee -a "$REPORT"
        log "       Relancer avec --offline pour certifier l'état LOCAL sans le réseau."
        FAILED_REASON="git fetch en échec"
        finish 3
    fi
    note "fetch        : ok"
else
    note "fetch        : sauté (--offline)"
    limit "fetch non fait (--offline) : l'écart avec origin/main peut être périmé"
fi

UPSTREAM="$(git -C "$REPO" rev-parse origin/main 2>/dev/null)"
BEHIND="$(git -C "$REPO" rev-list --count HEAD..origin/main 2>/dev/null)"
AHEAD="$(git -C "$REPO" rev-list --count origin/main..HEAD 2>/dev/null)"
note "origin/main  : $UPSTREAM"
note "écart        : $AHEAD commit(s) devant, $BEHIND derrière"

if [[ "${AHEAD:-0}" -gt 0 ]]; then
    # Deux lectures possibles d'un "en avance ET en retard" :
    #   (a) du travail local non publié          -> REFUS (on ne réécrit jamais ça)
    #   (b) l'amont a été réécrit (force-push)   -> secours + reset --keep, automatique
    # Le discriminant local est le reflog d'origin/main : un commit d'avance antérieur
    # à un ancien origin/main vient de l'amont, pas de nous. Reflog vide = pas de preuve
    # = refus (jamais de destruction silencieuse) sauf --accept-rewrite explicite.
    AHEAD_LIST="$(git -C "$REPO" rev-list "@{u}..HEAD" 2>/dev/null)"
    PREV_TIPS="$(git -C "$REPO" reflog show --format=%H origin/main 2>/dev/null | sort -u)"
    PRIVATE_N=0
    for c in $AHEAD_LIST; do
        found=0
        for t in $PREV_TIPS; do
            git -C "$REPO" merge-base --is-ancestor "$c" "$t" 2>/dev/null && { found=1; break; }
        done
        (( found )) || PRIVATE_N=$((PRIVATE_N + 1))
    done
    if [[ "$PRIVATE_N" -eq 0 && -n "$PREV_TIPS" ]]; then
        note "réécriture   : $AHEAD commit(s) d'avance, tous antérieurs à un ancien origin/main"
        note "               (reflog) — aucun travail privé en jeu"
        REWRITE=1
    elif (( ACCEPT_REWRITE )); then
        limit "amont réécrit accepté par --accept-rewrite : $AHEAD commit(s) d'avance, $PRIVATE_N sans preuve d'appartenance à l'amont"
        REWRITE=1
    else
        log "REFUS: $AHEAD commit(s) d'avance sur origin/main et $PRIVATE_N sans preuve d'appartenance"
        log "       à un ancien amont — possible travail local non poussé. Rien n'est touché."
        printf '%s\n' "$(git -C "$REPO" log --oneline "@{u}..HEAD" 2>/dev/null | head -10)" | sed 's/^/         /' | tee -a "$REPORT"
        log "       Si c'est du travail à garder : git push origin main."
        log "       Si c'est la trace d'un amont réécrit : relancer avec --accept-rewrite"
        log "       (branche de secours vivi/maj-backup-… créée AVANT le reset --keep)."
        FAILED_REASON="$PRIVATE_N commit(s) d'avance sans preuve d'amont réécrit"
        finish 3
    fi
    if [[ "$MODE" == "verify" ]]; then
        log "REFUS (--verify): amont réécrit ($AHEAD d'avance, $BEHIND derrière) — relancer SANS --verify"
        FAILED_REASON="amont réécrit en mode --verify"
        finish 3
    fi
    PULL_KIND="reset-keep"
    BACKUP_BRANCH="vivi/maj-backup-$(git -C "$REPO" rev-parse --short HEAD)-$TS"
    log "pull         : fast-forward IMPOSSIBLE (amont réécrit) — secours AVANT tout reset"
    if git -C "$REPO" branch "$BACKUP_BRANCH" HEAD 2>>"$TMP/pull.log"; then
        note "secours      : branche $BACKUP_BRANCH = $(git -C "$REPO" rev-parse --short HEAD)"
    else
        log "REFUS: impossible de créer la branche de secours $BACKUP_BRANCH — rien touché."
        FAILED_REASON="branche de secours impossible"
        finish 3
    fi
    if git -C "$REPO" reset --keep origin/main >> "$TMP/pull.log" 2>&1; then
        note "reset --keep : ok, HEAD = $(git -C "$REPO" rev-parse --short HEAD) (= origin/main)"
    else
        log "REFUS: reset --keep a échoué (fichiers suivis modifiés en conflit) :"
        tail -5 "$TMP/pull.log" | sed 's/^/         /' | tee -a "$REPORT"
        log "       La branche de secours $BACKUP_BRANCH existe ; rien n'est perdu."
        FAILED_REASON="reset --keep impossible"
        finish 3
    fi
elif [[ "${BEHIND:-0}" -eq 0 ]]; then
    PULL_KIND="none"
    note "pull         : rien à faire (déjà à origin/main)"
elif [[ "$MODE" == "verify" ]]; then
    log "REFUS (--verify): le dépôt est en retard de $BEHIND commit(s) — relancer SANS --verify"
    log "       (le mode vérification ne modifie jamais l'arbre pour autrui)."
    FAILED_REASON="dépôt en retard de $BEHIND commit(s) en mode --verify"
    finish 3
else
    if git -C "$REPO" pull --ff-only > "$TMP/pull.log" 2>&1; then
        PULL_KIND="ff"
        note "pull         : fast-forward, $BEHIND commit(s) (0 réécriture, 0 reset)"
    else
        # HEAD est un ancêtre d'origin/main : aucun travail local à préserver, donc un
        # ff qui échoue n'est pas une réécriture — c'est un obstacle (fichier non suivi
        # dans le chemin, index verrouillé…). Décision humaine, rien n'est forcé.
        log "REFUS: fast-forward impossible alors qu'aucun commit local n'est en avance :"
        tail -8 "$TMP/pull.log" | sed 's/^/         /' | tee -a "$REPORT"
        log "       Cause usuelle: un fichier NON SUIVI occupe le chemin d'un fichier ajouté"
        log "       en amont, ou l'index est verrouillé. Déplacer/renommer, puis relancer."
        FAILED_REASON="fast-forward impossible sans commit local en avance"
        finish 3
    fi
fi

SHA_AFTER="$(git -C "$REPO" rev-parse HEAD)"
note "HEAD après   : $SHA_AFTER"

# Fichiers non suivis : preuve d'intégrité par nom + taille + mtime.
untracked_snapshot > "$TMP/untracked-after.txt"
if ! diff -q "$TMP/untracked-before.txt" "$TMP/untracked-after.txt" >/dev/null; then
    log "ÉCHEC: les fichiers non suivis ont CHANGÉ pendant la synchronisation :"
    diff "$TMP/untracked-before.txt" "$TMP/untracked-after.txt" | sed 's/^/         /' | tee -a "$REPORT"
    FAILED_REASON="fichiers non suivis altérés"
    finish 3
fi
UNTRACKED_AFTER="$(wc -l < "$TMP/untracked-after.txt")"
note "non suivis   : $UNTRACKED_AFTER fichier(s), nom+taille+mtime IDENTIQUES avant/après"

# ==========================================================================
# 2. Compilation
# ==========================================================================
sec "2. COMPILATION (build/debug)"
[[ -x "$CLI" && -x "$GUI_BIN" && -x "$TESTS_BIN" ]] \
    || { log "ÉCHEC: binaires absents dans $BUILD_DIR — configurer/compiler d'abord (cmake -S . -B build/debug -G Ninja)."; FAILED_REASON="binaires absents"; finish 8; }
NEWEST_LINE="$(newest_source)"
NEWEST_SRC="${NEWEST_LINE%% *}"; NEWEST_SRC_FILE="${NEWEST_LINE#* }"
note "source le + récent : $NEWEST_SRC_FILE ($(date -d "@${NEWEST_SRC%.*}" '+%Y-%m-%d %H:%M:%S' 2>/dev/null))"

if [[ "$MODE" == "verify" ]]; then
    PENDING_STEPS="$(ninja_dry 2>/dev/null | grep -c '^\[[0-9]*/[0-9]*\]' || true)"
    if [[ "${PENDING_STEPS:-0}" -gt 0 ]]; then
        log "ÉCHEC (--verify): l'arbre n'est pas compilé à jour — $PENDING_STEPS étape(s) en attente."
        log "       Relancer sans --verify pour recompiler."
        FAILED_REASON="arbre non compilé ($PENDING_STEPS étapes en attente)"
        finish 8
    fi
    BUILD_RC=0; BUILD_NOWORK=1; BUILD_ERRORS=0; BUILD_WARNINGS=0
    note "ninja -n     : 0 étape en attente (binaires à jour, rien recompilé)"
else
    build_cmd > "$TMP/build.log" 2>&1
    BUILD_RC=$?
    BUILD_ERRORS="$(grep -c 'error:' "$TMP/build.log")"
    BUILD_WARNINGS="$(grep -c 'warning:' "$TMP/build.log")"
    if grep -q 'ninja: no work to do' "$TMP/build.log"; then BUILD_NOWORK=1; else BUILD_NOWORK=0; fi
    note "cmake/ninja  : rc=$BUILD_RC, $BUILD_ERRORS error, $BUILD_WARNINGS warning, no-work=$BUILD_NOWORK"
    if [[ "$BUILD_RC" -ne 0 ]]; then
        tail -25 "$TMP/build.log" | sed 's/^/         /' | tee -a "$REPORT"
        fail "build rouge (rc=$BUILD_RC, $BUILD_ERRORS error)"
        finish 4
    fi
fi

# ==========================================================================
# 3. Suite unitaire
# ==========================================================================
if [[ "$MODE" == "verify" && "$DO_TESTS" != "yes" ]]; then
    sec "3. SUITE UNITAIRE — SAUTÉE (--verify sans --with-tests)"
    limit "suite unitaire non rejouée en --verify (ajouter --with-tests pour la forcer)"
else
    sec "3. SUITE UNITAIRE"
    ( cd "$REPO" && timeout "$TEST_TIMEOUT" "$TESTS_BIN" ) > "$TMP/tests.log" 2>&1
    TESTS_RC=$?
    TC_LINE="$(grep -m1 '^test cases:' "$TMP/tests.log")"
    AS_LINE="$(grep -m1 '^assertions:' "$TMP/tests.log")"
    if [[ -n "$TC_LINE" ]]; then
        TC_TOTAL="$(printf '%s' "$TC_LINE" | awk -F'|' '{gsub(/[^0-9]/,"",$1); print $1}')"
        TC_PASS="$(field_num "$TC_LINE" passed)"
        TC_SKIP="$(field_num "$TC_LINE" skipped)"
        TC_FAIL="$(field_num "$TC_LINE" failed)"
        AS_TOTAL="$(printf '%s' "$AS_LINE" | awk -F'|' '{gsub(/[^0-9]/,"",$1); print $1}')"
        AS_PASS="$(field_num "$AS_LINE" passed)"
        note "test cases   : $TC_TOTAL | $TC_PASS passé(s) | ${TC_SKIP:-0} sauté(s) | ${TC_FAIL:-0} échoué(s)"
        note "assertions   : $AS_TOTAL | $AS_PASS passé(s)"
    else
        note "résumé Catch2 introuvable dans $TMP/tests.log (rc=$TESTS_RC)"
        limit "compteurs de la suite non lus (résumé absent) — rc=$TESTS_RC utilisé seul"
        TC_LINE=""; TC_TOTAL=""; TC_PASS=""; TC_SKIP=""; TC_FAIL=""
        AS_TOTAL=""; AS_PASS=""
    fi
    if [[ "$TESTS_RC" -ne 0 || "${TC_FAIL:-0}" -ne 0 ]]; then
        grep -E 'FAILED|error|failed' "$TMP/tests.log" | head -15 | sed 's/^/         /' | tee -a "$REPORT"
        fail "suite rouge (rc=$TESTS_RC, ${TC_FAIL:-?} cas en échec)"
        finish 5
    fi
    if [[ "${TC_SKIP:-0}" -gt 0 ]]; then
        REFS_ROOT="${VIKICAD_MAJ_REFS:-$HOME/computer}"
        # Nommer les SEULS kits absents : dire « pcbdoc-ref absent » alors qu'il est là
        # ferait douter d'une phase qui a bel et bien tourné (mesuré le 2026-11-30 sur
        # Vivi : pcbdoc-ref présent, sch-ref absent, et le rapport nommait les deux).
        absent_refs=()
        for d in pcbdoc-ref sch-ref; do
            [[ -d "$REFS_ROOT/$d" ]] || absent_refs+=("$REFS_ROOT/$d")
        done
        if [[ "${#absent_refs[@]}" -gt 0 ]]; then
            named="$(printf '%s, ' "${absent_refs[@]}")"; named="${named%, }"
            limit "$TC_SKIP cas de test SAUTÉS — kit(s) Altium de référence absent(s) ($named) : ce run ne dit rien de ces cas"
        else
            limit "$TC_SKIP cas de test SAUTÉS (voir $TMP/tests.log)"
        fi
    fi
fi

# ==========================================================================
# 4. gui-smoke (socket ET unité scopés par PID dans le harnais)
# ==========================================================================
if [[ "$DO_SMOKE" == "no" ]]; then
    sec "4. GUI-SMOKE — SAUTÉ (--no-smoke)"
    limit "gui-smoke sauté à la demande (--no-smoke) : aucune preuve d'interface dans ce run"
elif [[ "$MODE" == "verify" && "$DO_SMOKE" != "yes" ]]; then
    sec "4. GUI-SMOKE — SAUTÉ (--verify)"
    limit "gui-smoke non rejoué en --verify (ajouter --with-smoke pour le forcer)"
else
    sec "4. GUI-SMOKE"
    [[ -n "${VIKICAD_MAJ_SMOKE_CMD:-}" ]] || need xvfb-run
    # VIKICAD_SOCKET et VIKICAD_SMOKE_UNIT ne sont PAS fixés ici : le harnais les
    # scope lui-même par $$ (un nom fixe ferait tuer la GUI d'un autre run).
    smoke_cmd > "$TMP/gui-smoke.log" 2>&1
    SMOKE_RC=$?
    SMOKE_PASS="$(grep -c '^PASS' "$TMP/gui-smoke.log")"
    SMOKE_FAIL="$(grep -c '^FAIL' "$TMP/gui-smoke.log")"
    SMOKE_SKIP="$(grep -c '^SKIP' "$TMP/gui-smoke.log")"
    SMOKE_TOTAL=$(( SMOKE_PASS + SMOKE_FAIL + SMOKE_SKIP ))
    # Deux lignes finissent par "gui-smoke: " : le verdict puis "logs kept in …".
    SMOKE_VERDICT="$(grep '^gui-smoke:' "$TMP/gui-smoke.log" | grep -v 'logs kept' \
                     | tail -1 | sed 's/^gui-smoke: *//')"
    note "gui-smoke    : rc=$SMOKE_RC — $SMOKE_PASS PASS, $SMOKE_FAIL FAIL, $SMOKE_SKIP SKIP (total $SMOKE_TOTAL)"
    note "verdict      : ${SMOKE_VERDICT:-<absent>}"
    if [[ "$SMOKE_RC" -ne 0 || "${SMOKE_FAIL:-0}" -ne 0 ]]; then
        grep '^FAIL' "$TMP/gui-smoke.log" | head -10 | sed 's/^/         /' | tee -a "$REPORT"
        fail "gui-smoke rouge (rc=$SMOKE_RC, $SMOKE_FAIL FAIL)"
        finish 6
    fi
    if [[ "${SMOKE_SKIP:-0}" -gt 0 ]]; then
        limit "$SMOKE_SKIP phase(s) gui-smoke SAUTÉES (kits Altium/Gerber absents) : $(grep '^SKIP' "$TMP/gui-smoke.log" | awk -F'|' '{print $2}' | tr -s ' ' | paste -sd',' -)"
    fi
fi

# ==========================================================================
# 5. Binaires : la DATE prouve la fraîcheur (--version ne nomme que la source)
# ==========================================================================
sec "5. BINAIRES"
BIN_CLI_MTIME="$(stat -c '%y' "$CLI" 2>/dev/null)"
BIN_GUI_MTIME="$(stat -c '%y' "$GUI_BIN" 2>/dev/null)"
BIN_TESTS_MTIME="$(stat -c '%y' "$TESTS_BIN" 2>/dev/null)"
note "vikicad-cli   : $(stat -c '%s o %y' "$CLI" 2>/dev/null)"
note "vikicad (gui) : $(stat -c '%s o %y' "$GUI_BIN" 2>/dev/null)"
note "vikicad-tests : $(stat -c '%s o %y' "$TESTS_BIN" 2>/dev/null)"
note "(--version nomme la version + le SHA compilés ; la DATE ci-dessus prouve la fraîcheur)"

STALE_BIN=""
for b in "$CLI" "$GUI_BIN" "$TESTS_BIN"; do
    [[ "$(stat -c %Y "$b")" -ge "${NEWEST_SRC%.*}" ]] || STALE_BIN+=" $b"
done
if [[ -n "$STALE_BIN" ]]; then
    fail "binaire(s) ANTÉRIEUR(S) à la source la plus récente ($NEWEST_SRC_FILE) :$STALE_BIN"
    finish 8
fi
note "fraîcheur     : les trois binaires sont postérieurs à $NEWEST_SRC_FILE"

# ==========================================================================
# 6. GUI vivante : relance (document sauvegardé avant), sinon limite nommée
# ==========================================================================
sec "6. GUI VIVANTE"
if [[ -z "$GUI_PIDS" ]]; then
    note "aucune GUI ne tournait à l'arrivée : rien à relancer"
elif (( ! RELAUNCH )); then
    limit "GUI vivante (PID $(echo $GUI_PIDS)) NON relancée (--no-relaunch) : elle garde son image supprimée jusqu'à fermeture"
else
    CUR_INODE="$(stat -c %i "$GUI_BIN")"
    for pid in $GUI_PIDS; do
        [[ -d "/proc/$pid" ]] || { note "PID $pid a disparu entre-temps"; continue; }
        exe_inode="$(stat -Lc %i "/proc/$pid/exe" 2>/dev/null)"
        if [[ "$exe_inode" == "$CUR_INODE" ]]; then
            note "PID $pid charge déjà l'image courante (inode $CUR_INODE) : pas de relance"
            continue
        fi
        sock="$(proc_env "$pid" VIKICAD_SOCKET)"; sock="${sock:-vikicad}"
        disp="$(proc_env "$pid" DISPLAY)"; qpa="$(proc_env "$pid" QT_QPA_PLATFORM)"; xauth="$(proc_env "$pid" XAUTHORITY)"
        unit="$(unit_of_pid "$pid")"
        snap="/tmp/vikicad-maj-$TS-gui$pid.vkd"
        if VIKICAD_SOCKET="$sock" timeout 60 "$CLI" connect ping >/dev/null 2>&1; then
            if VIKICAD_SOCKET="$sock" timeout 300 "$CLI" connect save "$snap" > "$TMP/guisave-$pid.json" 2>&1; then
                GUI_SNAPSHOT="$snap"; note "document de la GUI sauvegardé : $snap"
            else
                limit "document de la GUI PID $pid non sauvegardé par IPC (voir $TMP/guisave-$pid.json)"
            fi
        else
            limit "socket '$sock' de la GUI PID $pid injoignable : document non sauvegardé avant relance"
        fi
        if [[ -z "$unit" ]]; then
            limit "GUI PID $pid lancée HORS unité systemd : non tuée (un humain la relancera ; son image reste supprimée jusque-là)"
            continue
        fi
        systemctl --user stop "$unit" 2>/dev/null
        systemctl --user reset-failed "$unit" 2>/dev/null
        if systemd-run --user --unit="$unit" --collect \
              --setenv=QT_QPA_PLATFORM="${qpa:-xcb}" \
              --setenv=VIKICAD_SOCKET="$sock" \
              ${disp:+--setenv=DISPLAY="$disp"} \
              ${xauth:+--setenv=XAUTHORITY="$xauth"} \
              "$GUI_BIN" > "$TMP/relaunch-$pid.log" 2>&1; then
            ok=""
            for _ in $(seq 1 50); do
                VIKICAD_SOCKET="$sock" timeout 10 "$CLI" connect ping >/dev/null 2>&1 && { ok=1; break; }
                sleep 0.2
            done
            newpid="$(systemctl --user show -p MainPID --value "$unit" 2>/dev/null)"
            if [[ -n "$ok" ]]; then
                GUI_RELAUNCHED=1
                note "unité $unit relancée : MainPID $newpid, socket '$sock' répond"
                [[ "$(stat -Lc %i "/proc/$newpid/exe" 2>/dev/null)" == "$CUR_INODE" ]] \
                    && note "image chargée = binaire courant (inode $CUR_INODE), démarrée $(ps -o lstart= -p "$newpid" 2>/dev/null | tr -s ' ')" \
                    || limit "unité $unit relancée mais l'image chargée n'a pas l'inode du binaire courant"
            else
                fail "unité $unit relancée mais son socket ne répond pas (voir $TMP/relaunch-$pid.log)"
            fi
        else
            fail "relance de l'unité $unit impossible (voir $TMP/relaunch-$pid.log)"
        fi
    done
    [[ -n "$GUI_SNAPSHOT" ]] && note "état de la fenêtre : $GUI_SNAPSHOT (à rouvrir si besoin)"
fi

# ==========================================================================
# 7. Preuves métier : le binaire doit RÉPONDRE, pas seulement exister
# ==========================================================================
sec "7. PREUVES MÉTIER"
PROOF_DIR="$(mktemp -d "$TMP/proof.XXXXXX")"
if (( DEFAULT_PROOF )); then
    timeout 180 "$CLI" new --exec "RECT 0,0 40,30" --exec "EXTRUDE 10 1" \
        --exec "DESCRIBE" --save-as "$PROOF_DIR/temoin.vkd" > "$PROOF_DIR/temoin.json" 2>&1
    if msg="$(json_proof_check "$PROOF_DIR/temoin.json" 'volume=12000\.0 mm3' 2>&1)"; then
        PROOF_OK=$((PROOF_OK + 1))
        note "OK  [défaut] RECT 40x30 x EXTRUDE 10 -> $msg"
    else
        PROOF_FAIL=$((PROOF_FAIL + 1))
        log "   KO  [défaut] géométrie volume 12000 mm3 : $msg"
        fail "preuve métier par défaut muette (géométrie)"
        finish 7
    fi
else
    limit "preuve métier par défaut sautée (--no-default-proof) : aucune preuve géométrique dans ce run"
fi

if (( ${#PROOFS[@]} )); then
    [[ -e "$DOC" ]] || { log "ÉCHEC: document des preuves introuvable: $DOC"; FAILED_REASON="--doc introuvable"; finish 7; }
    note "document     : $DOC"
    i=0
    for p in "${PROOFS[@]}"; do
        i=$((i + 1))
        cmd="${p%% => *}"; rx=""
        [[ "$p" == *" => "* ]] && rx="${p#* => }"
        timeout "$PROOF_TIMEOUT" "$CLI" open "$DOC" --exec "$cmd" > "$PROOF_DIR/proof-$i.json" 2>&1
        if msg="$(json_proof_check "$PROOF_DIR/proof-$i.json" "$rx" 2>&1)"; then
            PROOF_OK=$((PROOF_OK + 1))
            note "OK  [$cmd] $msg"
        else
            PROOF_FAIL=$((PROOF_FAIL + 1))
            log "   KO  [$cmd] $msg"
            fail "preuve métier muette: $cmd"
            finish 7
        fi
    done
else
    # Aucun document témoin n'est livré avec le dépôt : le repli est explicite, et nommé
    # comme LIMITE — un run sans --doc ne prouve rien sur un format métier.
    if [[ -z "$DOC" ]]; then
        limit "aucun document témoin (--doc) : seule la preuve GÉOMÉTRIE est jouée — aucune preuve sur un format métier (.PcbDoc, .SchDoc, Gerber) dans ce run"
    fi
    note "aucune preuve --proof supplémentaire fournie par l'appelant"
fi

# ==========================================================================
# 8. État final
# ==========================================================================
sec "8. ÉTAT FINAL"
UNTRACKED_FINAL_N="$(git -C "$REPO" ls-files --others --exclude-standard 2>/dev/null | wc -l)"
UNTRACKED_DELTA=$(( UNTRACKED_FINAL_N - UNTRACKED_BEFORE ))
note "main         : $(git -C "$REPO" rev-parse HEAD) $([[ "$(git -C "$REPO" rev-parse HEAD)" == "$(git -C "$REPO" rev-parse origin/main)" ]] && echo '= origin/main')"
note "branche      : $(git -C "$REPO" rev-parse --abbrev-ref HEAD)"
note "non suivis   : $UNTRACKED_FINAL_N (delta $UNTRACKED_DELTA pendant le run — artefacts de test possibles)"
if [[ -n "$BACKUP_BRANCH" ]]; then
    note "secours      : $BACKUP_BRANCH (trace de l'amont réécrit, non poussée)"
fi
note "tests        : ${TC_TOTAL:-n/a} cas, ${TC_PASS:-n/a} passé(s), ${TC_SKIP:-0} sauté(s)"
note "gui-smoke    : ${SMOKE_VERDICT:-sauté}"
note "preuves      : $PROOF_OK ok, $PROOF_FAIL ko"

finish 0
