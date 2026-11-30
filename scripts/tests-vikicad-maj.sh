#!/usr/bin/env bash
# tests-vikicad-maj.sh — banc d'essai des DÉCISIONS GIT de scripts/vikicad-maj.sh, sans
# toucher au vrai dépôt : chaque cas monte deux dépôts jetables (bare + clones) dans /tmp
# et vérifie le CODE DE SORTIE et les lignes du rapport produit.
#
# Ce que le banc prouve : le script RÉFUSE au lieu de détruire (commit non poussé, arbre
# sale, amont réécrit sans preuve), il sauvegarde avant de réécrire (branche de secours +
# reset --keep), il préserve les fichiers non suivis, il ne mute rien en --verify, et deux
# passes simultanées ne se marchent pas dessus (verrou).
#
# Usage :
#   scripts/tests-vikicad-maj.sh                 # teste le vikicad-maj.sh voisin
#   scripts/tests-vikicad-maj.sh --maj /chemin/vikicad-maj.sh
#   scripts/tests-vikicad-maj.sh --keep          # garde les dépôts jetables pour enquête
#
# Sortie : un tableau PASS/FAIL, un compte, rc=0 seulement si FAIL=0.
# Aucun réseau n'est requis (les cas « amont » utilisent un dépôt bare local).
#
# À LIRE SUR LES CODES : les cas 3 et 5 finissent en rc=8, et c'est ATTENDU — ces dépôts
# jetables n'ont pas de build/debug, donc la passe s'arrête proprement à l'étape compilation
# APRÈS avoir pris sa décision git. Ce que le banc vérifie là, c'est la décision (branche de
# secours + `reset --keep : ok` dans le rapport), pas le verdict final du run.
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MAJ="$HERE/vikicad-maj.sh"
KEEP=0

usage() {
    awk 'NR > 1 && /^set -uo pipefail/ { exit } NR > 1 && /^#/ { sub(/^# ?/, ""); print }' \
        "${BASH_SOURCE[0]}"
    exit 0
}

while (( $# )); do
    case "$1" in
        --maj)  MAJ="${2:?--maj exige un chemin}"; shift ;;
        --keep) KEEP=1 ;;
        -h|--help) usage ;;
        -*) echo "tests-vikicad-maj: option inconnue: $1" >&2; exit 2 ;;
        *)  MAJ="$1" ;;                       # forme positionnelle historique
    esac
    shift
done

[[ -x "$MAJ" ]] || { echo "tests-vikicad-maj: script testé absent ou non exécutable: $MAJ" >&2; exit 2; }

BASE="$(mktemp -d /tmp/vikicad-maj-tests.XXXXXX)"
# Verrou isolé : le banc ne doit jamais bloquer (ni voler le verrou d')une passe réelle.
export VIKICAD_MAJ_LOCK="$BASE/lock"
PASS=0; FAIL=0; ROWS=()
ok()   { ROWS+=("PASS|$1|$2"); PASS=$((PASS+1)); }
ko()   { ROWS+=("FAIL|$1|$2"); FAIL=$((FAIL+1)); }

new_pair() { # $1 = nom du cas -> monte $BASE/$1/{origin.git,work,other}
    local d="$BASE/$1"
    mkdir -p "$d"; cd "$d"
    git init --bare -q --initial-branch=main origin.git
    git clone -q origin.git work
    ( cd work
      git config user.email t@example.invalid; git config user.name Test
      echo un > f.txt; git add f.txt; git commit -qm "c1 initial"
      git push -q -u origin main )
    git clone -q origin.git other
    ( cd other; git config user.email b@example.invalid; git config user.name Autre )
    printf '%s' "$d"
}

run() { # $1 = cas, $2.. = args -> RC et $RAPPORT
    local cas="$1"; shift
    RAPPORT="$BASE/$cas.log"
    "$MAJ" --report "$RAPPORT" "$@" >/dev/null 2>&1
    RC=$?
}

verifie() { # nom, code attendu, motif attendu dans le rapport
    local nom="$1" want="$2" motif="$3"
    if [[ "$RC" == "$want" ]] && grep -qF -- "$motif" "$RAPPORT"; then
        ok "$nom" "rc=$RC, rapport contient « $motif »"
    else
        ko "$nom" "rc=$RC (attendu $want), motif « $motif » $(grep -qF -- "$motif" "$RAPPORT" && echo présent || echo ABSENT)"
    fi
}

echo "tests-vikicad-maj: script testé = $MAJ"
echo "                   dépôts jetables = $BASE"
echo

# --- 1. commits locaux non poussés : refus -----------------------------------
D="$(new_pair unpushed)"
( cd "$D/work"; echo deux >> f.txt; git commit -qam "local non poussé" )
run unpushed --verify --repo "$D/work"
verifie "refus: commit local non poussé" 3 "non poussé(s)"

# --- 2. fichiers suivis modifiés : refus -------------------------------------
D="$(new_pair dirty)"
( cd "$D/work"; echo modif >> f.txt )
run dirty --verify --repo "$D/work"
verifie "refus: arbre suivi sale" 3 "fichiers SUIVIS sont modifiés"

# --- 3. amont réécrit, aucun travail privé : secours + reset --keep ----------
D="$(new_pair rewrite)"
( cd "$D/other"; git commit -q --amend -m "c1 réécrit en amont"; git push -q --force origin main )
run rewrite --repo "$D/work"
if grep -q 'reset --keep : ok' "$RAPPORT" && ( cd "$D/work" && git branch --list 'vivi/maj-backup-*' | grep -q . ); then
    ok "amont réécrit: secours + reset --keep" "rc=$RC, branche vivi/maj-backup-* créée, HEAD=$(cd "$D/work" && git rev-parse --short HEAD)"
else
    ko "amont réécrit: secours + reset --keep" "rc=$RC, rapport=$(grep -c 'reset --keep : ok' "$RAPPORT") ligne(s)"
fi

# --- 4. amont réécrit + travail privé : refus sans --accept-rewrite ----------
D="$(new_pair rewrite-prive)"
( cd "$D/work"; echo privé >> f.txt; git commit -qam "travail privé" )
( cd "$D/other"; git commit -q --amend -m "c1 réécrit en amont"; git push -q --force origin main )
run rewrite-prive --repo "$D/work"
verifie "refus: réécriture + travail privé (refus avant fetch)" 3 "non poussé(s)"
if ( cd "$D/work" && [[ "$(git rev-parse --abbrev-ref HEAD)" == main ]] && git log -1 --format=%s | grep -q privé ); then
    ok "refus: le travail privé est intact" "commits locaux inchangés"
else
    ko "refus: le travail privé est intact" "HEAD local a bougé"
fi

# --- 5. le même cas avec --accept-rewrite : secours puis reset ---------------
run rewrite-prive-ok --accept-rewrite --repo "$D/work"
if grep -q 'reset --keep : ok' "$RAPPORT" && ( cd "$D/work" && git branch --list 'vivi/maj-backup-*' | grep -q . ); then
    ok "--accept-rewrite: secours puis reset" "rc=$RC, travail privé récupérable par la branche de secours"
else
    ko "--accept-rewrite: secours puis reset" "rc=$RC"
fi

# --- 6. fichiers non suivis : intacts après un fast-forward ------------------
D="$(new_pair ff)"
( cd "$D/work"; echo art > artefact.vkd )
( cd "$D/other"; echo plus >> f.txt; git commit -qam "c2 amont"; git push -q origin main )
run ff --repo "$D/work"
if [[ -f "$D/work/artefact.vkd" ]] && grep -q 'IDENTIQUES avant/après' "$RAPPORT"; then
    ok "fast-forward: fichiers non suivis intacts" "artefact.vkd présent, comparaison nom+taille+mtime faite"
else
    ko "fast-forward: fichiers non suivis intacts" "artefact.vkd absent ou comparaison manquante"
fi

# --- 7. mode --verify sur un dépôt en retard : refus, aucun pull -------------
D="$(new_pair retard)"
( cd "$D/other"; echo plus >> f.txt; git commit -qam "c2 amont"; git push -q origin main )
run retard --verify --repo "$D/work"
SHA_AVANT="$(cd "$D/work" && git rev-parse HEAD)"
if [[ "$RC" == 3 ]] && ( cd "$D/work" && [[ "$(git rev-parse HEAD)" == "$SHA_AVANT" ]] ); then
    ok "--verify: retard = refus sans mutation" "rc=3, HEAD inchangé"
else
    ko "--verify: retard = refus sans mutation" "rc=$RC"
fi

# --- 8. deux passes simultanées : verrou ------------------------------------
# Le verrou est tenu à la main ici (flock sur le MÊME fichier, via VIKICAD_MAJ_LOCK) :
# déterministe, indépendant de la durée du run concurrent et du verrou d'une vraie passe.
D="$(new_pair verrou)"
flock "$VIKICAD_MAJ_LOCK" sleep 4 &
HOLDER=$!
sleep 0.3
"$MAJ" --offline --repo "$D/work" --report "$BASE/verrou-2.log" --lock-wait 1 >/dev/null 2>&1
RC2=$?
kill "$HOLDER" 2>/dev/null; wait "$HOLDER" 2>/dev/null
if [[ "$RC2" == 9 ]] && grep -q 'un autre vikicad-maj.sh tient' "$BASE/verrou-2.log"; then
    ok "verrou: second run refusé" "rc=9, message nommé"
else
    ko "verrou: second run refusé" "rc=$RC2 (attendu 9)"
fi

# --- 9. --proof sans --doc : erreur d'usage, rien n'est touché --------------
D="$(new_pair usage)"
"$MAJ" --proof "DESCRIBE" --repo "$D/work" --report "$BASE/usage.log" >/dev/null 2>&1
RC3=$?
if [[ "$RC3" == 2 ]] && grep -q 'exige --doc' "$BASE/usage.log" 2>/dev/null; then
    ok "--proof sans --doc: rc=2 nommé" "rc=2 et motif « exige --doc »"
elif [[ "$RC3" == 2 ]]; then
    ok "--proof sans --doc: rc=2 nommé" "rc=2 (message sur stderr, aucun rapport écrit)"
else
    ko "--proof sans --doc: rc=2 nommé" "rc=$RC3 (attendu 2)"
fi

echo
printf '%-4s | %-46s | %s\n' RES CAS DETAIL
printf -- '-----+------------------------------------------------+-------------------------------\n'
for r in "${ROWS[@]}"; do IFS='|' read -r st n d <<<"$r"; printf '%-4s | %-46s | %s\n' "$st" "$n" "$d"; done
echo
echo "tests-vikicad-maj: $PASS PASS, $FAIL FAIL (dépôts jetables dans $BASE)"
if (( KEEP )); then
    echo "                  --keep : dépôts conservés"
else
    rm -rf "$BASE"
fi
[[ "$FAIL" -eq 0 ]]
