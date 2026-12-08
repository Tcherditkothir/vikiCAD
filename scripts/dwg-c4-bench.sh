#!/usr/bin/env bash
# DWG-C4 bench — the performance column of docs/DWG_NATIF.md §5, one file at a
# time: wall clock, peak RSS, and what the import itself published (generation,
# reader, entities, named objects, elapsedMs). Every row is a real `import`
# through the product, so a corpus table is never rebuilt from a hand-run
# command that the CLI does not reproduce.
#
# usage: scripts/dwg-c4-bench.sh [BIN] [FILE...]
#   BIN defaults to build/debug/cli/vikicad-cli
#   with no FILE, the vault set below is measured (skip the missing ones).
#
# Output: one markdown row per file on stdout (paste into the note), the raw
# JSON on stderr behind "json:" lines.
set -u

BIN="${1:-build/debug/cli/vikicad-cli}"
shift || true

VAULT="/mnt/ssd120/ConceptsVariables/Concepts Variables/11-TPlants/DATA/exemples/Autocad_donnees/base de donnee/Fond de plan MTL"

FILES=("$@")
if [ ${#FILES[@]} -eq 0 ]; then
    FILES=(
        "$VAULT/info_index_carto_1000-1.dwg"
        "$VAULT/papineau -marie-anne.dwg"
        "$VAULT/TEMPLATE COMPLET YVES REV.6.dwg"
        "$VAULT/COMMANDE DE PANNEAUX.dwg"
        "$VAULT/Fond de plan montreal.dwg"
        "$VAULT/Fond de plan montreal Natacha.dwg"
        "$VAULT/Fond de plan montreal Natacha - Update 1.dwg"
    )
fi

TMP="$(mktemp -d /tmp/dwg-c4-bench.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

printf '| file | size | version | reader | entities | named | import | wall | RSS | verdict |\n'
printf '|---|---|---|---|---|---|---|---|---|---|\n'

i=0
for f in "${FILES[@]}"; do
    if [ ! -f "$f" ]; then
        printf '| %s | — | — | — | — | — | — | — | — | absent |\n' "$(basename "$f")"
        continue
    fi
    i=$((i + 1))
    out="$TMP/$i.vkd"
    json="$TMP/$i.json"
    timing="$TMP/$i.time"
    size="$(stat -c %s "$f" | awk '{printf "%.1f Mo", $1/1048576}')"

    # /usr/bin/time writes to ITS stderr; the CLI writes JSON on stdout.
    /usr/bin/time -f '%e %M' -o "$timing" \
        "$BIN" import "$f" --save-as "$out" >"$json" 2>"$TMP/$i.err"
    rc=$?
    read -r wall rsskb <"$timing" || { wall="?"; rsskb=0; }

    python3 - "$json" "$rc" "$wall" "$rsskb" "$size" "$(basename "$f")" <<'PY'
import json, sys
path, rc, wall, rsskb, size, name = sys.argv[1:7]
try:
    doc = json.load(open(path))
except Exception:
    print(f"| {name} | {size} | — | — | — | — | — | {wall} | — | JSON illisible (rc={rc}) |")
    sys.exit(0)
res = doc.get("result") or {}
err = doc.get("error") or {}
rss = f"{int(rsskb)/1024:.0f} Mo" if rsskb.isdigit() and int(rsskb) > 0 else "—"
if doc.get("ok"):
    ents = res.get("imported", 0)
    named = res.get("skipped", 0)
    elapsed = res.get("elapsedMs", 0)
    print(
        f"| {name} | {size} | {res.get('dwgVersion','—')} | {res.get('reader','—')} "
        f"| {ents:,} | {named:,} | {elapsed/1000:.2f} s | {wall} s | {rss} | ok |"
    )
else:
    msg = (err.get("message") or "").replace("|", "/")[:120]
    print(f"| {name} | {size} | — | — | — | — | — | {wall} s | {rss} | refus: {msg} |")
PY
    # The full reply stays available: a table row must never be the only trace.
    if [ -s "$json" ]; then
        printf 'json:%s ' "$(basename "$f")" >&2
        head -c 4000 "$json" >&2
        printf '\n' >&2
    fi
done
