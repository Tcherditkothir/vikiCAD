#!/usr/bin/env bash
# dwg-r2007-bench.sh — the P3 acceptance bench, replayable.
#
# The corpus (docs/DWG_NATIF.md §2.1) holds no AC1021 file: 435 AC1027 and 16
# AC1032. The P3 acceptance set is therefore DERIVED, exactly as note C0 said
# it would have to be — the same real plans, rewritten as R2007 by GNU
# LibreDWG 0.15 (`dwgrewrite --as r2007`), then read back by the native reader
# and compared type by type with the same plan read natively in its own
# container. Same drawing, two containers: a difference there is the
# container's fault, not the plan's.
#
# What it prints per file: time, RSS, entities placed, objects named,
# layers, and the container/parity lines the reader publishes.
#
# Usage:
#   scripts/dwg-r2007-bench.sh                 # bench + parity
#   scripts/dwg-r2007-bench.sh --no-parity     # bench only
#   DWG_R2007_FILES="31h05 yves" scripts/dwg-r2007-bench.sh
#   DWG_R2007_OUT=/tmp/out scripts/dwg-r2007-bench.sh
#
# Needs: dwgrewrite (GNU LibreDWG 0.15), python3, /usr/bin/time. Nothing is
# written inside the repository, and the rewrites live in $OUT (a 2,1 Mo plan
# becomes a 2,1 Mo rewrite; the 622 Mo one is not part of this set).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CLI=${VIKICAD_BENCH_CLI:-$ROOT/build/debug/cli/vikicad-cli}
DWGREWRITE=${DWGREWRITE:-$HOME/vikicad-deps/install-0.15/bin/dwgrewrite}
OUT=${DWG_R2007_OUT:-/tmp/dwg-r2007-bench}
VAULT=${DWG_R2007_VAULT:-/mnt/ssd120/ConceptsVariables/Concepts Variables/11-TPlants/DATA/exemples/Autocad_donnees/base de donnee}
MTL="$VAULT/Fond de plan MTL"
FILES=${DWG_R2007_FILES:-"31h05 papineau yves commande"}
PARITY=1
[ "${1:-}" = "--no-parity" ] && PARITY=0

mkdir -p "$OUT/results" "$OUT/rewrites"

path_of() {
    case "$1" in
        31h05)    echo "$MTL/Update 2017-2019/31H05-010-3436_2017-2019.dwg" ;;
        papineau) echo "$MTL/papineau -marie-anne.dwg" ;;
        yves)     echo "$MTL/FICHIER INSTALLATION CAD/TEMPLATE COMPLET YVES REV.6.dwg" ;;
        commande) echo "$VAULT/TEMPLATES/COMMANDE DE PANNEAUX.dwg" ;;
        *) return 1 ;;
    esac
}

[ -x "$CLI" ] || { echo "missing $CLI (build first)" >&2; exit 1; }
[ -x "$DWGREWRITE" ] || { echo "missing $DWGREWRITE (LibreDWG 0.15)" >&2; exit 1; }

measure() { # measure <file.dwg> <out.vkd> <json>
    /usr/bin/time -f "TIME %e RSS %M" -o "$3.time" \
        "$CLI" import "$1" --save-as "$2" >"$3" 2>"$3.err"
}

echo "== files: $FILES"
printf '%-10s %6s %8s %9s %8s %7s %7s  %s\n' file vs time_s RSS_kB entities named layers parity
for key in $FILES; do
    dwg=$(path_of "$key") || { echo "   $key: unknown key" >&2; continue; }
    if [ ! -f "$dwg" ]; then
        echo "   $key: SKIP (missing $dwg)" >&2
        continue
    fi
    rew="$OUT/rewrites/$key-r2007.dwg"
    if [ ! -s "$rew" ]; then
        "$DWGREWRITE" -y --as r2007 -o "$rew" "$dwg" >"$OUT/rewrites/$key.log" 2>&1 \
            || { echo "   $key: dwgrewrite --as r2007 failed" >&2; continue; }
    fi
    ver=$(head -c 6 "$rew")
    # 1) the rewrite, through the Reed-Solomon container.
    measure "$rew" "$OUT/results/$key-r2007.vkd" "$OUT/results/$key-r2007.json"
    rc=$?
    read -r _ secs _ rss <<<"$(cat "$OUT/results/$key-r2007.json.time" 2>/dev/null)"
    if [ $rc -ne 0 ]; then
        why=$(python3 -c 'import json,sys
try:
    print(json.load(open(sys.argv[1]))["error"]["detail"].splitlines()[0])
except Exception:
    print(open(sys.argv[1]).read()[:160].strip() or "(no JSON)")' \
            "$OUT/results/$key-r2007.json" 2>/dev/null)
        printf '%-10s %6s %8s  REFUSED: %s\n' "$key" "$ver" "$secs" "$why"
        continue
    fi
    # 2) the source plan, in its own container, for the type-by-type parity.
    measure "$dwg" "$OUT/results/$key-source.vkd" "$OUT/results/$key-source.json" \
        || { echo "   $key: source unreadable" >&2; continue; }
    parity=$(python3 - "$OUT/results/$key-r2007.vkd" "$OUT/results/$key-source.vkd" \
                     "$CLI" <<'PY'
import json, subprocess, sys
def report(vkd):
    out = subprocess.run([sys.argv[3], "query", vkd, "--describe"],
                         capture_output=True, text=True, timeout=300).stdout
    d = json.loads(out)["result"]["describe"]
    return d.get("import", {})
a, b = report(sys.argv[1]), report(sys.argv[2])
ka = {o["type"]: o["count"] for o in a.get("mappedObjects", [])}
kb = {o["type"]: o["count"] for o in b.get("mappedObjects", [])}
ua = {o["type"]: o["count"] for o in a.get("unknownObjects", [])}
ub = {o["type"]: o["count"] for o in b.get("unknownObjects", [])}
print("IDENTICAL" if (ka, ua) == (kb, ub) else "DIFFERS %s vs %s" % (ka, kb))
PY
)
    python3 - "$OUT/results/$key-r2007.json" "$key" "$ver" "$secs" "$rss" "$parity" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))["result"]
print("%-10s %6s %8s %9s %8s %7s %7s  %s" % (
    sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5], r["imported"],
    r["skipped"], len(r["layers"]), sys.argv[6]))
PY
done

echo
echo "== what the counters cannot say"
for key in $FILES; do
    [ -s "$OUT/results/$key-r2007.json" ] || continue
    python3 - "$OUT/results/$key-r2007.json" "$key" <<'PY'
import json, sys
try:
    r = json.load(open(sys.argv[1]))["result"]
except Exception:
    sys.exit(0)
lines = [m for m in r.get("messages", [])
         if m.startswith(("native ", "R2007 container", "bytes repaired",
                          "R2007 Reed-Solomon container", "model-space",
                          "import:"))
         or "repaired by the Reed-Solomon" in m]
if lines:
    print("   %s:" % sys.argv[2])
    for line in lines[:7]:
        print("     " + line.strip())
PY
done

echo
echo "results: $OUT"
