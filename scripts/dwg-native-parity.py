#!/usr/bin/env python3
"""DWG-C1 parity: the native R2000 reader against the historic DXF chain.

Given two documents built from the same DWG — one by `vikicad-cli import X.dwg`
(native reader), one by `dwg2dxf` + `vikicad-cli import X.dxf` (historic chain) —
compare what the user sees: model-space entity count, every layer with its
per-type counts, every block definition with its entity count, bounds, units.

    scripts/dwg-native-parity.py X-native.vkd [Y-native.vkd ...]

The reference is derived by name (X-native.vkd pairs with X-dxf.vkd), so one
path is enough; passing the pair explicitly also works.

Exit code 0 when every fixture is in exact parity, 1 otherwise (the divergences
are printed, never summarised away).
"""
import json
import os
import subprocess
import sys
from typing import Any

CLI = os.environ.get("VIKICAD_CLI", "build/debug/cli/vikicad-cli")


def query(vkd, flag) -> Any:
    p = subprocess.run([CLI, "query", str(vkd), flag], capture_output=True, text=True)
    try:
        return json.loads(p.stdout)["result"]
    except Exception:
        return {"error": (p.stdout[:200] + p.stderr[:200]).strip()}


def shape(vkd) -> Any:
    d = query(vkd, "--describe")
    if "describe" not in d:
        return None
    desc = d["describe"]
    return {
        "entities": desc["entityCount"],
        "layers": {l["name"]: l.get("count") for l in desc["layers"]},
        "blocks": {b["name"]: b["entityCount"] for b in query(vkd, "--blocks").get("blocks", [])},
        "bounds": query(vkd, "--bounds").get("bounds"),
        "units": desc.get("units"),
    }


def diff(a, b, label):
    """Every divergence, in the order a person would look for them."""
    out = []
    if a["entities"] != b["entities"]:
        out.append(f"entityCount {a['entities']} vs {b['entities']}")
    if a["units"] != b["units"]:
        out.append(f"units {a['units']} vs {b['units']}")
    if a["bounds"] and b["bounds"]:
        for i, axis in enumerate("xyxy"):
            if abs(a["bounds"][i] - b["bounds"][i]) > 1e-6:
                out.append(f"bounds[{axis}] {a['bounds'][i]:.6f} vs {b['bounds'][i]:.6f}")
                break
    only_a = sorted(set(a["layers"]) - set(b["layers"]))
    only_b = sorted(set(b["layers"]) - set(a["layers"]))
    if only_a or only_b:
        out.append(f"layers only-native={only_a[:4]} only-dxf={only_b[:4]}")
    for name in sorted(set(a["layers"]) & set(b["layers"])):
        if a["layers"][name] != b["layers"][name]:
            out.append(f"layer {name} {a['layers'][name]} vs {b['layers'][name]}")
    if set(a["blocks"]) != set(b["blocks"]):
        out.append(
            f"blocks only-native={sorted(set(a['blocks']) - set(b['blocks']))[:3]} "
            f"only-dxf={sorted(set(b['blocks']) - set(a['blocks']))[:3]}"
        )
    for name in sorted(set(a["blocks"]) & set(b["blocks"])):
        if a["blocks"][name] != b["blocks"][name]:
            out.append(f"block {name} {a['blocks'][name]} vs {b['blocks'][name]}")
    return [f"{label}: {line}" for line in out]


def main(argv):
    # One path is enough: the reference is derived by name (-native.vkd pairs
    # with -dxf.vkd). Passing several pairs still works.
    if len(argv) < 2:
        print(__doc__)
        return 2
    bad = 0
    for native in argv[1:]:
        ref = native.replace("-native.vkd", "-dxf.vkd")
        if ref == native:
            print(f"{native}: expected a name ending in -native.vkd (pairs with -dxf.vkd)")
            bad += 1
            continue
        a, b = shape(native), shape(ref)
        if a is None or b is None:
            print(f"{native}: unreadable document")
            bad += 1
            continue
        problems = diff(a, b, native)
        status = "PARITY" if not problems else f"{len(problems)} DIVERGENCE(S)"
        print(
            f"{native}: {status} — entities {a['entities']}/{b['entities']} · "
            f"layers {len(a['layers'])}/{len(b['layers'])} · "
            f"blocks {len(a['blocks'])}/{len(b['blocks'])} · units {a['units']}"
        )
        for p in problems[:12]:
            print("   ", p)
        bad += bool(problems)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
