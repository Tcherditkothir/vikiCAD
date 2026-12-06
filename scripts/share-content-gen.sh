#!/usr/bin/env bash
# LIB-15 — regenerate the SHIPPED library content in share/ from the REAL
# component packages kept outside the repository.
#
#   scripts/share-content-gen.sh [vikiCAD-root]
#
# The repository's user data stays in the user's home: the three packages below
# are vendor files (UltraLibrarian / SnapEDA), downloaded and described in
# scripts/importlib-proof.sh and docs/DEVLOG.md. They are NEVER copied into git;
# only the native .vkd entries and their STEP bodies produced by the SHIPPED
# IMPORTLIB gateway are.
#
# WHY A SCRIPT AND NOT HAND-WRITTEN SQL:
#   IMPORTLIB is the single gateway that reads the vendor formats, chooses the
#   authoritative one, compares the twin and runs FOOTCHECK. Calling it keeps
#   that decision in one place. The script then flattens its result into the
#   layout the shipped browser and the two scanners already read:
#
#     share/symbols/<NAME>.vkd + index.json
#     share/footprints/<NAME>.vkd + index.json
#     share/3d/<model file>
#
#   The index entries come from the IMPORTLIB index (itself read back from the
#   .vkd it wrote): the document stays the source of truth, this script only
#   merges and rewrites the relative 3D path so it resolves from the NEW folder.
#
# Re-running is idempotent: every destination file is removed before it is
# written, and the two indexes are rebuilt from the merged entries, so a second
# run leaves `git status` clean.
set -euo pipefail

ROOT="${1:-$(cd "$(dirname "$0")/.." && pwd)}"
CLI="${VIKICAD_CLI:-$ROOT/build/debug/cli/vikicad-cli}"
SYMBOLC="${VIKICAD_SYMBOLC:-$ROOT/build/debug/tools/symbolc}"
FOOTPRINTC="${VIKICAD_FOOTPRINTC:-$ROOT/build/debug/tools/footprintc}"
REF="${LIB15_REF:-$HOME/computer/importlib-ref}"
WORK="$(mktemp -d /tmp/lib15-gen.XXXXXX)"
trap 'rm -rf "$WORK"' EXIT

[ -x "$CLI" ] || { echo "share-content-gen: no CLI at $CLI (build first)" >&2; exit 2; }
[ -x "$SYMBOLC" ] || { echo "share-content-gen: no symbolc at $SYMBOLC (build first)" >&2; exit 2; }
[ -x "$FOOTPRINTC" ] || { echo "share-content-gen: no footprintc at $FOOTPRINTC (build first)" >&2; exit 2; }
[ -d "$REF" ] || { echo "share-content-gen: no packages at $REF" >&2; exit 2; }

# Baseline FIRST: symbolc and footprintc are the writers of the shipped 5+2
# entries and of the two index headers. Starting from them makes a re-run
# independent of what a previous run left in share/ — the definition of
# "generated" for a file that is committed. They are run in a SCRATCH folder:
# an SQLite save rewrites pages in place, so regenerating over the committed
# .vkd would change their bytes for no content change.
BASE="$WORK/baseline"
mkdir -p "$BASE/symbols" "$BASE/footprints"
"$SYMBOLC" "$BASE/symbols"
"$FOOTPRINTC" "$BASE/footprints"

# The three real components. b2b and div ship BOTH Altium and KiCad formats;
# sm02b is KiCad-only and ships NO symbol — IMPORTLIB names that absence.
PACKAGES=(b2b div sm02b)

for pkg in "${PACKAGES[@]}"; do
    [ -d "$REF/$pkg" ] || { echo "share-content-gen: missing $REF/$pkg" >&2; exit 2; }
    "$CLI" new --exec "IMPORTLIB $REF/$pkg $WORK/$pkg" > "$WORK/$pkg.json"
    if grep -q '"ok":false' "$WORK/$pkg.json"; then
        echo "share-content-gen: IMPORTLIB refused $pkg" >&2
        cat "$WORK/$pkg.json" >&2
        exit 1
    fi
done

python3 - "$ROOT" "$WORK" "${PACKAGES[@]}" <<'PY'
import json, os, shutil, sys
from pathlib import Path

root = Path(sys.argv[1]); work = Path(sys.argv[2]); packages = sys.argv[3:]
base = work / 'baseline'
symDir = root / 'share/symbols'
fpDir  = root / 'share/footprints'
d3Dir  = root / 'share/3d'
for d in (symDir, fpDir, d3Dir):
    d.mkdir(parents=True, exist_ok=True)

def read_index(path):
    with open(path, encoding='utf-8') as f:
        return json.load(f)

# Merge the imported indexes. The entries are what IMPORTLIB re-read from its
# own .vkd files — no entry is composed here.
symbols, footprints, trios = [], [], []
for pkg in packages:
    idx = read_index(work / pkg / 'index.json')
    for e in idx.get('symbols', []):
        src = work / pkg / e['file']
        e = dict(e)
        e['file'] = Path(e['file']).name
        symbols.append((pkg, e, src))
    for e in idx.get('footprints', []):
        src = work / pkg / e['file']
        e = dict(e)
        old = e['file']
        e['file'] = Path(old).name
        # The STEP body moves next to the footprints in share/3d/. Re-point the
        # reference at the NEW location; the name is the one IMPORTLIB chose.
        model = e.get('model')
        if isinstance(model, dict) and model.get('path'):
            leaf = Path(model['path']).name
            model = dict(model)
            model['path'] = '../3d/' + leaf
            e['model'] = model
            e['_step_src'] = work / pkg / '3d' / leaf
        footprints.append((pkg, e, src))
    for t in idx.get('trio', []):
        trios.append(dict(t))

def write_doc(src, dst):
    # Remove the SQLite sidecars as well: a stale -wal would shadow the copy.
    for suffix in ('', '-wal', '-shm'):
        p = Path(str(dst) + suffix)
        if p.exists():
            p.unlink()
    shutil.copyfile(src, dst)

for _, e, src in symbols:
    write_doc(src, symDir / e['file'])
for _, e, src in footprints:
    write_doc(src, fpDir / e['file'])
    step = e.pop('_step_src', None)
    if step is not None:
        target = d3Dir / Path(e['model']['path']).name
        if not target.exists() or target.stat().st_size != step.stat().st_size:
            shutil.copyfile(step, target)

# The two shipped indexes keep their own generator header / vocabulary. Merge
# into them rather than replacing their shape.
si = read_index(base / 'symbols/index.json')
fi = read_index(base / 'footprints/index.json')
known_s = {e['name'] for e in si['symbols']}
known_f = {e['name'] for e in fi['footprints']}
for _, e, _ in symbols:
    if e['name'] not in known_s:
        si['symbols'].append({k: v for k, v in e.items() if not k.startswith('_')})
for _, e, _ in footprints:
    if e['name'] not in known_f:
        fi['footprints'].append({k: v for k, v in e.items() if not k.startswith('_')})
fi.setdefault('trio', [])
known_t = {(t.get('symbol'), t.get('footprint')) for t in fi['trio']}
for t in trios:
    key = (t.get('symbol'), t.get('footprint'))
    if key not in known_t:
        fi['trio'].append(t)
si['symbols'].sort(key=lambda e: e['name'])
fi['footprints'].sort(key=lambda e: e['name'])
fi['trio'].sort(key=lambda t: t.get('footprint', ''))
with open(symDir / 'index.json', 'w', encoding='utf-8') as f:
    json.dump(si, f, ensure_ascii=False, indent=4)
    f.write('\n')
with open(fpDir / 'index.json', 'w', encoding='utf-8') as f:
    json.dump(fi, f, ensure_ascii=False, indent=4)
    f.write('\n')
print('share-content-gen: %d symbol(s), %d footprint(s), %d trio link(s), %d STEP file(s)'
      % (len(si['symbols']), len(fi['footprints']), len(fi['trio']), len(list(d3Dir.glob('*')))))
PY
