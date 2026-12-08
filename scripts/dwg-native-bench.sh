#!/usr/bin/env bash
# dwg-native-bench.sh — the C1 acceptance bench, replayable.
#
# Builds the R2000 bands docs/DWG_NATIF.md §5 P1 asks for — one real corpus plan
# per size class, rewritten with `dwgrewrite --as r2000` — then imports each one
# with the CLI of this tree and prints time, RSS, entity count, named skips and
# layer count. With --parity it also builds the reference document through the
# historic chain (`dwg2dxf` + the DXF reader) and diffs the two.
#
# Usage:
#   scripts/dwg-native-bench.sh                  # bench only
#   scripts/dwg-native-bench.sh --parity         # bench + parity
#   DWG_BENCH_BANDS="01-1Mo 02-2Mo" scripts/dwg-native-bench.sh
#   DWG_BENCH_OUT=/tmp/out scripts/dwg-native-bench.sh
#
# Needs: dwgrewrite and dwg2dxf (GNU LibreDWG; ~/vikicad-deps/install-0.15/bin
# works), python3, /usr/bin/time. Nothing is written inside the repository.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI=${VIKICAD_BENCH_CLI:-$ROOT/build/debug/cli/vikicad-cli}
DWGREWRITE=${DWGREWRITE:-$HOME/vikicad-deps/install-0.15/bin/dwgrewrite}
DWG2DXF=${DWG2DXF:-$HOME/vikicad-deps/install-0.15/bin/dwg2dxf}
OUT=${DWG_BENCH_OUT:-/tmp/dwg-native-bench}
BANDS=${DWG_BENCH_BANDS:-"01-1Mo 02-2Mo 03-10Mo 04-25Mo 05-75Mo 06-520Mo 07-571Mo"}
VAULT_ROOT=${DWG_BENCH_VAULT_ROOT:-/mnt/ssd120/ConceptsVariables}
CSV=${DWG_BENCH_CSV:-$ROOT/docs/dwg-corpus-2026-12-07.csv}
PARITY=0
[ "${1:-}" = "--parity" ] && PARITY=1

mkdir -p "$OUT/dwg" "$OUT/results" "$OUT/parity"
[ -x "$CLI" ] || { echo "missing $CLI (build first)" >&2; exit 1; }

# One real plan per size class, taken from the corpus index C0 produced
# (docs/dwg-corpus-2026-12-07.csv: one row per DWG with its measured size and
# what each reader did with it). For each band the smallest plan at or above the
# target size that LibreDWG 0.15 read without loss. Paths in the CSV are relative
# to the vault root.
band_source() {
    local target
    case "$1" in
        01-*) target=1048576 ;;
        02-*) target=2097152 ;;
        03-*) target=10485760 ;;
        04-*) target=26214400 ;;
        05-*) target=78643200 ;;
        06-*) target=524288000 ;;
        07-*) target=566231040 ;;
        *) return 1 ;;
    esac
    python3 - "$CSV" "$VAULT_ROOT" "$target" <<'PY'
import csv, os, sys
csv_path, root, target = sys.argv[1], sys.argv[2], int(sys.argv[3])
rows = [r for r in csv.DictReader(open(csv_path)) if r.get("read_015") == "ok"]
size = lambda r: int(r.get("bytes") or 0)
cands = [r for r in rows if size(r) >= target]
if not cands:
    sys.exit(1)
print(os.path.join(root, min(cands, key=size)["path"]))
PY
}

echo "== bands: $BANDS"
for band in $BANDS; do
    dwg=$OUT/dwg/$band.dwg
    if [ -s "$dwg" ]; then
        echo "   $band: already built"
        continue
    fi
    src=$(band_source "$band") || { echo "   $band: SKIP (no source in $CSV)" >&2; continue; }
    if [ ! -f "$src" ]; then
        echo "   $band: SKIP (missing $src)" >&2
        continue
    fi
    "$DWGREWRITE" --as r2000 -o "$dwg" "$src" >"$OUT/dwg/$band.log" 2>&1
    rc=$?
    printf '   %s: rc=%d %s (%s o)\n' "$band" "$rc" "$(head -c 6 "$dwg" 2>/dev/null)" \
        "$(stat -c %s "$dwg" 2>/dev/null)"
done

echo
echo "== native import (time, RSS, counters)"
printf '%-12s %8s %10s %10s %8s %7s\n' band time_s RSS_kB imported skipped layers
for band in $BANDS; do
    dwg=$OUT/dwg/$band.dwg
    [ -s "$dwg" ] || continue
    /usr/bin/time -f "TIME %e RSS %M" -o "$OUT/results/$band.time" \
        "$CLI" import "$dwg" --save-as "$OUT/results/$band.vkd" \
        >"$OUT/results/$band.json" 2>"$OUT/results/$band.err"
    rc=$?
    read -r _ secs _ rss <<<"$(cat "$OUT/results/$band.time" 2>/dev/null)"
    if [ $rc -ne 0 ]; then
        why=$(python3 -c 'import json,sys
try:
    print(json.load(open(sys.argv[1]))["error"]["detail"].splitlines()[0])
except Exception:
    print("(no JSON)")' "$OUT/results/$band.json" 2>/dev/null)
        printf '%-12s %8s %10s  refused: %s\n' "$band" "$secs" "$rss" "$why"
        continue
    fi
    python3 - "$OUT/results/$band.json" "$band" "$secs" "$rss" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))["result"]
print("%-12s %8s %10s %10s %8s %7s" % (
    sys.argv[2], sys.argv[3], sys.argv[4], r["imported"], r["skipped"], len(r["layers"])))
PY
done

echo
echo "== named skips (never silent)"
for band in $BANDS; do
    [ -s "$OUT/results/$band.json" ] || continue
    python3 - "$OUT/results/$band.json" "$band" <<'PY'
import json, sys
try:
    r = json.load(open(sys.argv[1]))["result"]
except Exception:
    sys.exit(0)
if r.get("skippedTypes"):
    print("   %-12s %s" % (sys.argv[2], ", ".join(r["skippedTypes"])))
PY
done

if [ "$PARITY" = 1 ]; then
    echo
    echo "== parity against the DXF chain (dwg2dxf + the DXF reader)"
    for band in $BANDS; do
        dwg=$OUT/dwg/$band.dwg
        [ -s "$dwg" ] || continue
        [ -s "$OUT/results/$band.vkd" ] || continue
        dxf=$OUT/parity/$band.dxf
        if [ ! -s "$dxf" ]; then
            "$DWG2DXF" -y -o "$dxf" "$dwg" >"$OUT/parity/$band.log" 2>&1 \
                || { echo "   $band: dwg2dxf failed"; continue; }
        fi
        "$CLI" import "$dxf" --save-as "$OUT/parity/$band-dxf.vkd" \
            >"$OUT/parity/$band-dxf.json" 2>/dev/null \
            || { echo "   $band: DXF unreadable"; continue; }
        cp -f "$OUT/results/$band.vkd" "$OUT/parity/$band-native.vkd"
    done
    VIKICAD_CLI=$CLI python3 "$ROOT/scripts/dwg-native-parity.py" "$OUT"/parity/*-native.vkd
fi
echo
echo "results: $OUT"
