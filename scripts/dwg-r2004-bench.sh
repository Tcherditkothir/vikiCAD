#!/usr/bin/env bash
# dwg-r2004-bench.sh — the C2 acceptance bench, replayable.
#
# Reads the real corpus files docs/DWG_NATIF.md §5 P2 names, with the CLI of
# this tree (native R2004-container reader), one at a time, and prints time,
# RSS, entity and layer counts, the named skips and the two facts the counters
# cannot say: how many block-owned entities were counted instead of
# instantiated, and which container/section map was read.
#
# With --parity it also builds the reference document through the historic
# chain (`dwg2dxf` + the DXF reader) and diffs the two with
# scripts/dwg-native-parity.py.
#
# Usage:
#   scripts/dwg-r2004-bench.sh                      # bench only
#   scripts/dwg-r2004-bench.sh --parity             # bench + parity
#   DWG_R2004_FILES="montreal papineau" scripts/dwg-r2004-bench.sh
#   DWG_R2004_OUT=/tmp/out scripts/dwg-r2004-bench.sh
#
# Needs: dwg2dxf (GNU LibreDWG; ~/vikicad-deps/install-0.15/bin works),
# python3, /usr/bin/time. Nothing is written inside the repository.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI=${VIKICAD_BENCH_CLI:-$ROOT/build/debug/cli/vikicad-cli}
DWG2DXF=${DWG2DXF:-$HOME/vikicad-deps/install-0.15/bin/dwg2dxf}
OUT=${DWG_R2004_OUT:-/tmp/dwg-r2004-bench}
VAULT=${DWG_R2004_VAULT:-/mnt/ssd120/ConceptsVariables/Concepts Variables/11-TPlants/DATA/exemples/Autocad_donnees/base de donnee}
MTL="$VAULT/Fond de plan MTL"
FILES=${DWG_R2004_FILES:-"montreal natacha natacha-update1 papineau info-index yves"}
PARITY=0
[ "${1:-}" = "--parity" ] && PARITY=1

mkdir -p "$OUT/results" "$OUT/parity"

path_of() {
    case "$1" in
        montreal)        echo "$MTL/Fond de plan montreal.dwg" ;;
        natacha)         echo "$MTL/Fond de plan montreal Natacha.dwg" ;;
        natacha-update1) echo "$MTL/Fond de plan montreal Natacha - Update 1.dwg" ;;
        papineau)        echo "$MTL/papineau -marie-anne.dwg" ;;
        info-index)      echo "$MTL/info_index_carto_1000-1.dwg" ;;
        yves)            echo "$MTL/FICHIER INSTALLATION CAD/TEMPLATE COMPLET YVES REV.6.dwg" ;;
        *) return 1 ;;
    esac
}

[ -x "$CLI" ] || { echo "missing $CLI (build first)" >&2; exit 1; }

echo "== files: $FILES"
printf '%-16s %8s %10s %10s %8s %7s  %s\n' file time_s RSS_kB imported skipped layers version
for key in $FILES; do
    dwg=$(path_of "$key") || { echo "   $key: unknown key" >&2; continue; }
    if [ ! -f "$dwg" ]; then
        echo "   $key: SKIP (missing $dwg)" >&2
        continue
    fi
    version=$(head -c 6 "$dwg")
    /usr/bin/time -f "TIME %e RSS %M" -o "$OUT/results/$key.time" \
        "$CLI" import "$dwg" --save-as "$OUT/results/$key.vkd" \
        >"$OUT/results/$key.json" 2>"$OUT/results/$key.err"
    rc=$?
    read -r _ secs _ rss <<<"$(cat "$OUT/results/$key.time" 2>/dev/null)"
    if [ $rc -ne 0 ]; then
        why=$(python3 -c 'import json,sys
try:
    print(json.load(open(sys.argv[1]))["error"]["detail"].splitlines()[0])
except Exception:
    print(open(sys.argv[1]).read()[:200].strip() or "(no JSON)")' \
            "$OUT/results/$key.json" 2>/dev/null)
        printf '%-16s %8s %10s  REFUSED: %s\n' "$key" "$secs" "$rss" "$why"
        continue
    fi
    python3 - "$OUT/results/$key.json" "$key" "$secs" "$rss" "$version" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))["result"]
print("%-16s %8s %10s %10s %8s %7s  %s" % (
    sys.argv[2], sys.argv[3], sys.argv[4], r["imported"], r["skipped"],
    len(r["layers"]), sys.argv[5]))
PY
done

echo
echo "== what the counters cannot say (first 6 detail lines per file)"
for key in $FILES; do
    [ -s "$OUT/results/$key.json" ] || continue
    python3 - "$OUT/results/$key.json" "$key" <<'PY'
import json, sys
try:
    r = json.load(open(sys.argv[1]))["result"]
except Exception:
    sys.exit(0)
lines = [m for m in r.get("messages", [])
         if m.startswith(("native ", "block-owned", "R2004 container", "AcDb:Handles",
                          "types left out"))]
if lines:
    print("   %s:" % sys.argv[2])
    for line in lines[:6]:
        print("     " + line)
PY
done

if [ "$PARITY" = 1 ]; then
    echo
    echo "== parity against the DXF chain (dwg2dxf + the DXF reader)"
    for key in $FILES; do
        [ -s "$OUT/results/$key.vkd" ] || continue
        dwg=$(path_of "$key")
        dxf=$OUT/parity/$key.dxf
        if [ ! -s "$dxf" ]; then
            "$DWG2DXF" -y -o "$dxf" "$dwg" >"$OUT/parity/$key.log" 2>&1 \
                || { echo "   $key: dwg2dxf failed"; continue; }
        fi
        "$CLI" import "$dxf" --save-as "$OUT/parity/$key-dxf.vkd" \
            >"$OUT/parity/$key-dxf.json" 2>/dev/null \
            || { echo "   $key: DXF unreadable"; continue; }
        cp -f "$OUT/results/$key.vkd" "$OUT/parity/$key-native.vkd"
    done
    VIKICAD_CLI=$CLI python3 "$ROOT/scripts/dwg-native-parity.py" "$OUT"/parity/*-native.vkd
fi
echo
echo "results: $OUT"
