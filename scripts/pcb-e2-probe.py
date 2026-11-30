#!/usr/bin/env python3
"""pcb-e2-probe.py — pick real, named targets on an open board over IPC.

E2 has to prove selection on a REAL board, with clicks a person could make —
not on ids pulled out of a list. This script asks the running VikiCAD, through
the same `query pick` verb the canvas answers with, which objects are
unambiguously reachable at which world points, and prints shell assignments:

    PAD_ID PAD_X PAD_Y PAD_LABEL
    TRACK_ID TRACK_X TRACK_Y TRACK_LABEL
    TEXT_ID TEXT_X TEXT_Y TEXT_LABEL
    OVER_X OVER_Y OVER_TOP OVER_SECOND OVER_TOP_RANK OVER_SECOND_RANK
    OVER_TOP_D OVER_SECOND_D

  * the pad/track/text are chosen so that a click at their point takes THAT
    object (top of the layer stack, nothing masked or locked above it);
  * the overlap point is one where at least two objects are hit and the chosen
    one is on a HIGHER layer than a second object that is strictly NEARER — the
    case where the CAM priority and "nearest wins" give different answers.

Usage:  pcb-e2-probe.py --cli ./build/debug/cli/vikicad-cli
Exits 1 when the board cannot supply one of the three, so the harness fails
loudly instead of asserting on an empty label.
"""
import argparse
import json
import subprocess
import sys


def rpc(cli, *args):
    out = subprocess.run([cli, "connect", *args], capture_output=True, text=True)
    try:
        return json.loads(out.stdout)
    except json.JSONDecodeError:
        return {}


def view(cli):
    d = rpc(cli, "query", "view")
    v = d.get("result", {}).get("view", {})
    c = v.get("canvas", {})
    return v.get("center", {}), v.get("pixels_per_mm", 0.0), c


def entities(cli):
    d = rpc(cli, "query", "entities")
    return d.get("result", {}).get("entities", [])


def pick(cli, x, y):
    d = rpc(cli, "query", "pick", f"{x:.4f}", f"{y:.4f}")
    return d.get("result", {}).get("pick", {})


def centre(b):
    return (b[0] + b[2]) / 2.0, (b[1] + b[3]) / 2.0


def corners(b):
    return [(b[0], b[1]), (b[2], b[1]), (b[0], b[3]), (b[2], b[3])]


def sample_points(e, limit=6):
    """Points worth probing on one entity: segment midpoints when the geometry
    is a polyline (a long track's bbox centre can sit under silk), else the box
    centre and its corners."""
    b = e.get("bounds")
    if not b:
        return []
    pts = []
    geom = e.get("geom") or {}
    poly = geom.get("points") or geom.get("vertices")
    if isinstance(poly, list) and len(poly) >= 2:
        step = max(1, (len(poly) - 1) // limit)
        for i in range(0, len(poly) - 1, step):
            a, c = poly[i], poly[i + 1]
            pts.append(((a[0] + c[0]) / 2.0, (a[1] + c[1]) / 2.0))
            if len(pts) >= limit:
                break
    if not pts:
        pts = [centre(b)] + corners(b)
    return pts[:limit]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cli", required=True)
    ap.add_argument("--max-probes", type=int, default=80)
    ap.add_argument("--only", choices=["all", "track", "pad", "text"],
                    default="all",
                    help="probe only one family (the harness hides the silk "
                         "before asking for a clickable track)")
    a = ap.parse_args()

    ents = entities(a.cli)
    if not ents:
        print("error: the open document has no entities", file=sys.stderr)
        return 1

    probes = 0
    found = {}

    centre_world, ppm, canvas = view(a.cli)
    if not ppm or not canvas:
        print("error: the canvas does not publish a view mapping", file=sys.stderr)
        return 1

    def pixel_of(x, y):
        """The ROOT pixel a click at world (x, y) lands on — the same arithmetic
        the harness uses, so the two cannot disagree."""
        px = round(canvas["x"] + canvas["w"] / 2 + (x - centre_world["x"]) * ppm)
        py = round(canvas["y"] + canvas["h"] / 2 - (y - centre_world["y"]) * ppm)
        return px, py

    def world_of(px, py):
        """... and back: the world point the CANVAS will derive from that pixel.
        At ~9 px/mm one pixel is ~0.11 mm, more than the pick tolerance, so a
        point chosen in millimetres is not the point that gets clicked. Every
        candidate below is therefore validated at its own pixel."""
        return (centre_world["x"] + (px - canvas["x"] - canvas["w"] / 2) / ppm,
                centre_world["y"] - (py - canvas["y"] - canvas["h"] / 2) / ppm)

    def stable(x, y, want):
        ex, ey = world_of(*pixel_of(x, y))
        p = top_at(ex, ey)
        return bool(p) and p.get("chosen") == want

    def top_at(x, y):
        nonlocal probes
        probes += 1
        p = pick(a.cli, x, y)
        if not p.get("candidates"):
            return None
        return p

    # --- one pad, one track, one silk text, each the TOP of its point -------
    # In "all" mode the TRACK is deliberately left out: at fit zoom the pick
    # tolerance is 6 px, so on a dense board a track's own midpoint is legitimately
    # taken by the silkscreen printed over it. The harness probes the track with
    # the text family hidden (`--only track`), which is the gesture that makes it
    # clickable at all.
    wants = ("pad", "designator")
    if a.only == "track":
        wants = ("track",)
    elif a.only == "pad":
        wants = ("pad",)
    elif a.only == "text":
        wants = ("designator",)
    for want in wants:
        for e in ents:
            role = e.get("pcb.role")
            if role != want:
                continue
            # A netted object is what the inspection proof is about: prefer one.
            if want in ("pad", "track") and not e.get("pcb.net"):
                continue
            b = e.get("bounds")
            if not b:
                continue
            hit = None
            for (x, y) in sample_points(e):
                p = top_at(x, y)
                if probes > a.max_probes:
                    break
                if not p:
                    continue
                top = p["candidates"][0]
                if (top["id"] == e["id"] and top.get("reachable")
                        and stable(x, y, e["id"])):
                    hit = (x, y, top)
                    break
            if not hit:
                continue
            x, y, top = hit
            label_bits = [role]
            if e.get("pcb.pad"):
                label_bits.append(str(e["pcb.pad"]))
            label_bits.append(str(top.get("layer", "")))
            net = e.get("pcb.net") or ""
            label_bits.append("net " + net if net else "no net")
            comp = e.get("pcb.comp") or ""
            if comp:
                label_bits.append(comp)
            found[want] = (e["id"], x, y, " · ".join(label_bits).strip())
            break
        if want in found:
            continue
        if want == "designator":  # any silkscreen text will do
            for e in ents:
                if e.get("pcb.role") not in ("text", "comment", "designator"):
                    continue
                for (x, y) in sample_points(e, limit=3):
                    p = top_at(x, y)
                    if not p:
                        continue
                    top = p["candidates"][0]
                    if top["id"] != e["id"] or not top.get("reachable"):
                        continue
                    if not stable(x, y, e["id"]):
                        continue
                    found["designator"] = (
                        e["id"], x, y,
                        f"{e.get('pcb.role')} {e.get('pcb.text', '')} · {top.get('layer', '')}")
                    break
                if "designator" in found:
                    break

    # --- the priority point: a nearer object BENEATH the chosen one --------
    overlap = None
    for e in ents:
        if e.get("pcb.role") not in ("pad", "designator", "comment", "text", "track"):
            continue
        b = e.get("bounds")
        if not b:
            continue
        for (x, y) in [centre(b)] + corners(b):
            p = top_at(x, y)
            if probes > a.max_probes * 3 or overlap:
                break
            cands = p.get("candidates") or [] if p else []
            if len(cands) < 2:
                continue
            top, second = cands[0], cands[1]
            if not (top.get("reachable") and second.get("reachable")):
                continue
            if top["layer_rank"] <= second["layer_rank"]:
                continue
            if second["distance_mm"] >= top["distance_mm"] + 1e-9:
                continue  # we want the *nearer* object to be the loser
            if not stable(x, y, top["id"]):
                continue
            overlap = (x, y, top, second)
            break
        if overlap:
            break

    def q(s):
        return "'" + str(s).replace("'", "'\"'\"'") + "'"

    for key in wants:
        if key not in found:
            print(f"error: no {key} found where a click takes it", file=sys.stderr)
            return 1

    # A single-family run answers only that family: the harness asks for a
    # clickable track with the text family hidden, in its own probe.
    if a.only != "all":
        tid, tx, ty, tlabel = found["track"]
        print(f"TRACK_ID={tid}")
        print(f"TRACK_X={tx:.4f}")
        print(f"TRACK_Y={ty:.4f}")
        print(f"TRACK_LABEL={q(tlabel)}")
        return 0

    if not overlap:
        print("error: no point where the priority rule overrides distance", file=sys.stderr)
        return 1

    pid, px, py, plabel = found["pad"]
    sid, sx, sy, slabel = found["designator"]
    ox, oy, otop, osecond = overlap


    print(f"PAD_ID={pid}")
    print(f"PAD_X={px:.4f}")
    print(f"PAD_Y={py:.4f}")
    print(f"PAD_NET={q(next((e.get('pcb.net') or '' for e in ents if e['id'] == pid), ''))}")
    print(f"PAD_COMP={q(next((e.get('pcb.comp') or '' for e in ents if e['id'] == pid), ''))}")
    print(f"TEXT_ID={sid}")
    print(f"TEXT_X={sx:.4f}")
    print(f"TEXT_Y={sy:.4f}")
    print(f"TEXT_LABEL={q(slabel)}")
    print(f"OVER_X={ox:.4f}")
    print(f"OVER_Y={oy:.4f}")
    print(f"OVER_TOP={otop['id']}")
    print(f"OVER_TOP_LAYER={q(otop.get('layer', ''))}")
    print(f"OVER_TOP_RANK={otop['layer_rank']}")
    print(f"OVER_TOP_D={otop['distance_mm']:.6f}")
    print(f"OVER_SECOND={osecond['id']}")
    print(f"OVER_SECOND_LAYER={q(osecond.get('layer', ''))}")
    print(f"OVER_SECOND_RANK={osecond['layer_rank']}")
    print(f"OVER_SECOND_D={osecond['distance_mm']:.6f}")
    print(f"PROBES={probes}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
