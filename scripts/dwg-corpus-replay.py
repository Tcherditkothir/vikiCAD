#!/usr/bin/env python3
"""DWG-C5 — replay the whole referenced corpus through the product, then aggregate.

One `vikicad-cli open FILE --exec DESCRIBE` per DWG (no .vkd is written: a
1,6 M-entity document is not an artifact), one JSON line per file in the
`--jsonl` output, and the closing table of docs/DWG_NATIF.md §6 on stdout:
files read, reader, versions, entities, every named loss with its population,
failures and the slowest files.

The point of the exercise is the criterion the chantier was opened on: no
`ok:true` on a document that lost content in silence. Every file that names an
object is counted with its type and population; a file that answers `ok` with
zero entities, or a refusal, is printed as a failure and makes the exit code 1.

usage:
    scripts/dwg-corpus-replay.py [--root DIR] [--jsonl FILE] [--timeout S]

Defaults: --root the vault of docs/DWG_NATIF.md §2, --jsonl a temp file removed
at the end, --timeout 900 s per file.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from collections import Counter

CLI = os.environ.get("VIKICAD_CLI", "build/debug/cli/vikicad-cli")
# The vault root of docs/DWG_NATIF.md §2: 451 DWG. One plan
# (2021AMC21082P1.dwg) lives above `base de donnee`, so the root is the vault
# itself and not the sub-folder the reference tables name.
DEFAULT_ROOT = "/mnt/ssd120/ConceptsVariables"


def named_counts(messages):
    """The 'types left out (named, counted): 3 HATCH, 2 VIEWPORT' line, parsed."""
    for m in messages:
        if not m.startswith("types left out"):
            continue
        out = {}
        payload = m.split(":", 1)[1] if ":" in m else ""
        for part in payload.split(","):
            bits = part.strip().split(" ", 1)
            if len(bits) != 2:
                continue
            try:
                out[bits[1].strip()] = int(bits[0])
            except ValueError:
                continue
        return out
    return {}


def measure(path, timeout):
    t0 = time.time()
    try:
        p = subprocess.run([CLI, "open", path, "--exec", "DESCRIBE"],
                           capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return {"path": path, "bytes": os.path.getsize(path), "ok": False,
                "error": f"timeout after {timeout} s", "wall": timeout}
    wall = time.time() - t0
    try:
        d = json.loads(p.stdout)
    except Exception:
        return {"path": path, "bytes": os.path.getsize(path), "rc": p.returncode,
                "ok": False, "wall": round(wall, 2),
                "error": ("unparsable JSON: " + p.stdout[-160:]).strip()}
    r = d.get("result") or {}
    e = d.get("error") or {}
    return {
        "path": path,
        "bytes": os.path.getsize(path),
        "rc": p.returncode,
        "ok": bool(d.get("ok")),
        "wall": round(wall, 2),
        "version": r.get("dwgVersion"),
        "reader": r.get("reader"),
        "entities": r.get("imported"),
        "layers": len(r.get("layers") or []),
        "named": named_counts(r.get("messages") or []),
        "error": ((e.get("code") or "") + " " + (e.get("message") or ""))[:200],
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.environ.get("VIKICAD_DWG_VAULT", DEFAULT_ROOT))
    ap.add_argument("--jsonl", default="")
    ap.add_argument("--timeout", type=int, default=900)
    args = ap.parse_args()

    files = []
    for dp, _, fn in os.walk(args.root):
        for f in fn:
            if f.lower().endswith(".dwg"):
                files.append(os.path.join(dp, f))
    if not files:
        print(f"no .dwg under {args.root}", file=sys.stderr)
        return 2
    # Small to large, so a slow giant never hides the state of the corpus.
    files.sort(key=lambda p: (os.path.getsize(p), p))

    out_path = args.jsonl or tempfile.mkstemp(prefix="dwg-replay-", suffix=".jsonl")[1]
    rows = []
    with open(out_path, "w") as out:
        for n, path in enumerate(files, 1):
            row = measure(path, args.timeout)
            rows.append(row)
            out.write(json.dumps(row) + "\n")
            out.flush()
            print(f"[{n}/{len(files)}] {os.path.basename(path)} ok={row.get('ok')} "
                  f"ent={row.get('entities')} {row.get('wall')}s", file=sys.stderr)

    ok = [r for r in rows if r.get("ok")]
    bad = [r for r in rows if not r.get("ok")]
    empty = [r for r in ok if not (r.get("entities") or 0)]
    types = Counter()
    with_named = 0
    for r in rows:
        if r.get("named"):
            with_named += 1
            types.update(r["named"])

    print(f"files            {len(rows)}")
    print(f"read             {len(ok)}/{len(rows)}  ({' '.join(sorted(set(str(r.get('reader')) for r in ok)))})")
    print("versions         " + ", ".join(f"{v} {n}" for v, n in
                                          Counter(r.get("version") for r in ok).most_common()))
    print(f"entities         {sum((r.get('entities') or 0) for r in ok):,}".replace(",", " "))
    print(f"ok with 0 entity {len(empty)}" + (f"  {[r['path'] for r in empty]}" if empty else ""))
    print(f"named losses     {sum(types.values())} object(s) in {with_named} file(s)")
    for t, n in types.most_common():
        print(f"  {t:<18} {n}")
    if bad:
        print("FAILURES")
        for r in bad:
            print(f"  {r['path']}: {r.get('error')}")
    print("slowest          " + ", ".join(
        f"{r['path'].rsplit('/', 1)[-1]} {r['wall']}s" for r in
        sorted(ok, key=lambda r: r.get("wall", 0), reverse=True)[:5]))
    print(f"jsonl            {out_path}")
    return 1 if bad or empty else 0


if __name__ == "__main__":
    sys.exit(main())
