#!/usr/bin/env bash
# open-dialog-proof.sh — OUVRIR-FICHIER (t_a27ebb22) visual proof.
#
# Builds the REAL QFileDialog (setupFileDialog(), no exec()) under Xvfb, starts
# it on the mounted data disk (/mnt/ssd120 by default) and photographs the
# dialog: the sidebar places (LSB — /mnt/ssd120, MODELS, Media_and_Games_SSD,
# ssd240-data, Accueil, Document), the current folder and its files, the
# "Aller au chemin… (Ctrl+L)" button, in the vikiCAD dark theme.
#
# Usage: scripts/open-dialog-proof.sh [OUT_DIR]
# Env:   VIKICAD_DIALOG_SHOT_DOC  document path that sets the start folder
#                                 (default /mnt/ssd120/x.vkd)
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/build/debug/tests/gui/vikicad-gui-open-dialog-tests"
OUT="${1:-/tmp/vikicad-open-dialog-proof}"
TMP="$(mktemp -d /tmp/vikicad-open-dialog-env.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

if [[ ! -x "$BIN" ]]; then
    echo "open-dialog-proof: missing $BIN — build with: cmake --build build/debug --target vikicad-gui-open-dialog-tests" >&2
    exit 1
fi
mkdir -p "$OUT"

export VIKICAD_RECENT="$TMP/recent.json"
export VIKICAD_DIALOG_DIRS="$TMP/dialogdirs.json"
export VIKICAD_SOCKET="vikicad-open-dialog-proof-$$"
DOC="${VIKICAD_DIALOG_SHOT_DOC:-/mnt/ssd120/x.vkd}"
SHOT="$OUT/open-dialog-ssd120.png"

VIKICAD_DIALOG_SHOT="$SHOT" VIKICAD_DIALOG_SHOT_DOC="$DOC" \
    xvfb-run -a env QT_QPA_PLATFORM=xcb "$BIN" screenshotOfTheRealDialog
rc=$?
if [[ $rc -ne 0 || ! -s "$SHOT" ]]; then
    echo "open-dialog-proof: FAIL (rc=$rc, shot='$SHOT')" >&2
    exit 1
fi
echo "open-dialog-proof: OK — $SHOT"
ls -l "$SHOT"
sha256sum "$SHOT"
exit 0
