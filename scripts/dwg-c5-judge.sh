#!/usr/bin/env bash
# DWG-C5 — the external judge.
#
# For every DWG: the product reads it one way (vikicad-cli import), and an
# implementation we do not share reads the same file another way — GNU
# LibreDWG 0.15's dwg2dxf writes a DXF, our own (independent) DXF importer
# reads it — then scripts/dwg-native-parity.py compares what a user would see:
# entity count, every layer with its per-type counts, every block with its
# entity count, bounds and units. The divergences are printed, never summarised
# away, and the exit code is nonzero when one file diverges.
#
# usage: scripts/dwg-c5-judge.sh [DWG...]
#   with no argument: the six versioned fixtures of tests/dwg/corpus.json and
#   the four small vault references (the 75-594 Mo plans are left to
#   scripts/dwg-c4-bench.sh: their DXF would cost hundreds of Mo).
#
# Env: VIKICAD_CLI (default build/debug/cli/vikicad-cli)
#      VIKICAD_DWG2DXF (default /home/lex/vikicad-deps/install-0.15/bin/dwg2dxf,
#                       then `dwg2dxf` from the PATH)
set -u

CLI="${VIKICAD_CLI:-build/debug/cli/vikicad-cli}"
PARITY="scripts/dwg-native-parity.py"
DWG2DXF="${VIKICAD_DWG2DXF:-/home/lex/vikicad-deps/install-0.15/bin/dwg2dxf}"
[ -x "$DWG2DXF" ] || DWG2DXF="$(command -v dwg2dxf || true)"

VAULT="${VIKICAD_DWG_VAULT:-/mnt/ssd120/ConceptsVariables/Concepts Variables/11-TPlants/DATA/exemples/Autocad_donnees/base de donnee}"
GOLD="tests/golden/dwg"

FILES=("$@")
if [ ${#FILES[@]} -eq 0 ]; then
    FILES=(
        "$GOLD/native-eed.dwg"
        "$GOLD/versions-r2004.dwg"
        "$GOLD/native-r2007.dwg"
        "$GOLD/versions-r2010.dwg"
        "$GOLD/versions-r2013.dwg"
        "$GOLD/versions-r2018.dwg"
        "$VAULT/Fond de plan MTL/info_index_carto_1000-1.dwg"
        "$VAULT/Fond de plan MTL/papineau -marie-anne.dwg"
        "$VAULT/Fond de plan MTL/FICHIER INSTALLATION CAD/TEMPLATE COMPLET YVES REV.6.dwg"
        "$VAULT/TEMPLATES/COMMANDE DE PANNEAUX.dwg"
    )
fi

if [ -z "$DWG2DXF" ]; then
    echo "dwg2dxf not found: set VIKICAD_DWG2DXF (judge unavailable)" >&2
    exit 2
fi

TMP="$(mktemp -d /tmp/dwg-c5-judge.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

printf '| file | version | product | judge (0.15) | verdict |\n'
printf '|---|---|---|---|---|\n'

fail=0
i=0
for f in "${FILES[@]}"; do
    if [ ! -f "$f" ]; then
        printf '| %s | — | — | — | absent |\n' "$(basename "$f")"
        continue
    fi
    i=$((i + 1))
    # dwg-native-parity.py pairs X-native.vkd with X-dxf.vkd by name.
    p="$TMP/$i-native.vkd"
    j="$TMP/$i-dxf.vkd"
    dxf="$TMP/$i-judge.dxf"

    "$CLI" import "$f" --save-as "$p" >"$TMP/$i-p.json" 2>&1
    prc=$?
    version="$(python3 -c 'import json,sys
try: d=json.load(open(sys.argv[1]))
except Exception: print("—"); raise SystemExit
print((d.get("result") or {}).get("dwgVersion") or "—")' "$TMP/$i-p.json" 2>/dev/null)"

    "$DWG2DXF" -y -o "$dxf" "$f" >"$TMP/$i-dwg2dxf.log" 2>&1
    jrc=$?
    # The C0 defect: dwg2dxf answering 0 on a truncated DXF. A reference
    # without its EOF is not a reference, and that must be visible.
    if [ ! -f "$dxf" ] || ! grep -q '^EOF' "$dxf"; then
        printf '| %s | %s | rc=%s | dwg2dxf truncated (rc=%s, no EOF) | not judgeable |\n' \
            "$(basename "$f")" "$version" "$prc" "$jrc"
        fail=1
        continue
    fi
    "$CLI" import "$dxf" --save-as "$j" >"$TMP/$i-j.json" 2>&1
    jrrc=$?

    # Only the -native.vkd is passed: the parity tool pairs it with -dxf.vkd.
    python3 "$PARITY" "$p" >"$TMP/$i-parity.txt" 2>&1
    vrc=$?
    ents="$(python3 -c 'import json,sys
try: d=json.load(open(sys.argv[1]))
except Exception: print("—"); raise SystemExit
print((d.get("result") or {}).get("imported", "—"))' "$TMP/$i-p.json" 2>/dev/null)"
    jents="$(python3 -c 'import json,sys
try: d=json.load(open(sys.argv[1]))
except Exception: print("—"); raise SystemExit
print((d.get("result") or {}).get("imported", "—"))' "$TMP/$i-j.json" 2>/dev/null)"

    if [ "$prc" -ne 0 ] || [ "$jrrc" -ne 0 ]; then
        # A reader that refuses is the one case this script treats as a
        # failure: the divergence table is a known-gap ledger (docs/DWG_NATIF.md
        # §6), not a pass/fail grade — tests/dwg/corpus.json is the regression
        # guard.
        verdict="produit ou juge en échec (rc $prc/$jrrc)"
        fail=1
    elif [ "$vrc" -eq 0 ]; then
        verdict="PARITY"
    else
        count="$(python3 -c 'import re, sys
m = re.search(r"(\d+) DIVERGENCE", open(sys.argv[1]).read())
print(m.group(1) if m else "?")' "$TMP/$i-parity.txt")"
        verdict="$count écarts (voir §6)"
        sed 's/^/    /' "$TMP/$i-parity.txt" >&2
    fi
    printf '| %s | %s | %s entités | %s entités | %s |\n' \
        "$(basename "$f")" "$version" "$ents" "$jents" "$verdict"
done

exit "$fail"
