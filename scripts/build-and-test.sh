#!/usr/bin/env bash
# Configure, build and test VikiCAD. Usage: scripts/build-and-test.sh [Debug|Release]
set -euo pipefail

BUILD_TYPE="${1:-Debug}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="$ROOT/build/${BUILD_TYPE,,}"

GENERATOR=()
command -v ninja >/dev/null && GENERATOR=(-G Ninja)

cmake -S "$ROOT" -B "$BUILD_DIR" "${GENERATOR[@]}" -DCMAKE_BUILD_TYPE="$BUILD_TYPE"
cmake --build "$BUILD_DIR" --parallel
ctest --test-dir "$BUILD_DIR" --output-on-failure

# Banc des CHEMINS D'ÉCHEC de l'outil de mise à jour (scripts/vikicad-maj.sh) : codes de
# sortie 4/5/6/7/8/9, socket IPC périmé et relance de GUI, par injection — aucun binaire du
# build n'est remplacé et rien n'est recompilé (~50 s). Il tourne ici pour ne pas pourrir ;
# il nomme ses sauts (session systemd --user ou Xvfb absents, GUI non construite).
if [[ -x "$ROOT/scripts/tests-vikicad-maj-echecs.sh" ]]; then
    echo "== banc vikicad-maj : chemins d'échec (injection) =="
    VIKICAD_REAL_CLI="$BUILD_DIR/cli/vikicad-cli" VIKICAD_REAL_GUI="$BUILD_DIR/gui/vikicad" \
        "$ROOT/scripts/tests-vikicad-maj-echecs.sh" || {
            echo "scripts/build-and-test.sh: banc vikicad-maj en échec" >&2
            exit 1
        }
fi
