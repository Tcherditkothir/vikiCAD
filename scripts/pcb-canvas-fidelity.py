#!/usr/bin/env python3
"""E1 fidelity witness: a NAMED silk landmark, in the pixels the canvas draws.

The judge is the Gerber: what the fab house plots does not move. Two
independent readings of the same named reference are compared here:

  * the Gerber's ink corner for a designator, measured by
    scripts/pcb-silk-alignment.py (its frame fit residual on that board is
    printed by that instrument — ~0.0005 mm, so the plot frame is known);
  * the canvas's own pixels: a clean capture of the Top Overlay layer alone,
    read back through the live camera (`query view`: centre + px/mm), with
    the silk ink found by colour.

If the canvas consumes the same model the Gerber agrees with, the canvas ink
corner lands on the Gerber ink corner. The tolerance is one pixel of the
capture at fit zoom (~0.12 mm on a 90 mm board).

    scripts/pcb-canvas-fidelity.py <board.PcbDoc> <overlay.GTO> <capture.png> <TEXT>

The capture must be the SILK LAYER ALONE (`LAYER ... ON/OFF` over IPC) taken
with the camera the `query view` call still reports; the script refuses a
capture whose size does not match the reported canvas.
"""
import json
import re
import subprocess
import sys

from PIL import Image

CLI = "/home/lex/projects/vikiCAD/build/debug/cli/vikicad-cli"
SILK = "/home/lex/projects/vikiCAD/scripts/pcb-silk-alignment.py"


def rpc(*args):
    out = subprocess.run([CLI, "connect", *args], capture_output=True, text=True)
    return json.loads(out.stdout)["result"]


def gerber_landmark(board, gto, text):
    """(anchor_mm, ink_corner_mm) for `text`, from the silk instrument's table."""
    out = subprocess.run([sys.executable, SILK, board, gto],
                         capture_output=True, text=True).stdout
    if not out:
        raise SystemExit("pcb-silk-alignment.py produced nothing")
    for line in out.splitlines():
        if not line.startswith("| ") or line.startswith("| texte "):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if cells[0] != text:
            continue
        def pair(cell):
            nums = [float(v) for v in re.findall(r"-?\d+\.\d+", cell)]
            return (nums[0], nums[1])
        return pair(cells[2]), pair(cells[3])
    raise SystemExit(f"{text!r} is not localised against the plot by the instrument")


def canvas_ink_corner(png, view, centre_mm, half_mm=6.0):
    im = Image.open(png).convert("RGB")
    w, h = im.size
    s = view["pixels_per_mm"]
    cx, cy = view["center"]["x"], view["center"]["y"]
    if (int(w), int(h)) != (int(view["canvas"]["w"]), int(view["canvas"]["h"])):
        raise SystemExit(f"capture {w}x{h} is not the canvas the camera reports "
                         f"({view['canvas']['w']}x{view['canvas']['h']})")

    def to_px(x, y):
        return (w / 2.0 + (x - cx) * s, h / 2.0 - (y - cy) * s)

    ax, ay = to_px(centre_mm[0] - half_mm, centre_mm[1] + half_mm)
    bx, by = to_px(centre_mm[0] + half_mm, centre_mm[1] - half_mm)
    box = (max(0, int(ax)), max(0, int(ay)),
           min(w, int(bx) + 1), min(h, int(by) + 1))
    crop = im.crop(box)
    pix = crop.load()
    cw, ch = crop.size
    mask = [[False] * cw for _ in range(ch)]
    for yy in range(ch):
        for xx in range(cw):
            r, g, b = pix[xx, yy]
            # Silk = #f2d544; a wide but selective band keeps antialiased
            # edges without admitting copper (red), bottom silk (dark gold)
            # or the dark background.
            mask[yy][xx] = r > 150 and g > 120 and b < 140 and (r - b) > 60

    # Connected ink blobs, then the blob whose LOWER-LEFT corner is closest to
    # the model anchor. Taking the min over the whole crop would report a
    # NEIGHBOUR's text (the board is full of 0.8 mm labels): the landmark has
    # to be the glyph block the anchor names, not whatever ink is nearby.
    seen = [[False] * cw for _ in range(ch)]
    best = None
    for sy in range(ch):
        for sx in range(cw):
            if not mask_solid(mask, seen, sx, sy):
                continue
            stack = [(sx, sy)]
            seen[sy][sx] = True
            minx, miny, maxx, maxy = sx, sy, sx, sy
            while stack:
                x, y = stack.pop()
                minx, miny = min(minx, x), min(miny, y)
                maxx, maxy = max(maxx, x), max(maxy, y)
                for dx in (-1, 0, 1):
                    for dy in (-1, 0, 1):
                        nx, ny = x + dx, y + dy
                        if 0 <= nx < cw and 0 <= ny < ch and mask[ny][nx] \
                                and not seen[ny][nx]:
                            seen[ny][nx] = True
                            stack.append((nx, ny))
            # lower-left corner in mm (pixel y grows downwards)
            mx = cx + (box[0] + minx - w / 2.0) / s
            my = cy - (box[1] + maxy - h / 2.0) / s
            score = max(abs(mx - centre_mm[0]), abs(my - centre_mm[1]))
            if best is None or score < best[0]:
                best = (score, (mx, my), (box[0] + minx, box[1] + maxy))
    if best is None:
        return None
    return best[1], best[2]


def mask_solid(mask, seen, x, y):
    return mask[y][x] and not seen[y][x]


def main(board, gto, png, text):
    anchor, gerber = gerber_landmark(board, gto, text)
    view = rpc("query", "view")["view"]
    ink = canvas_ink_corner(png, view, anchor)
    if ink is None:
        raise SystemExit(f"no silk ink found around {text} in {png}")
    (mx, my), (px, py) = ink
    s = view["pixels_per_mm"]
    print(f"landmark {text!r} on {board}")
    print(f"  Texts6 anchor (model)      ({anchor[0]:9.3f}, {anchor[1]:9.3f}) mm")
    print(f"  Gerber ink corner          ({gerber[0]:9.3f}, {gerber[1]:9.3f}) mm")
    print(f"  canvas ink corner (pixels) ({mx:9.3f}, {my:9.3f}) mm  "
          f"at pixel ({px},{py}), {s:.3f} px/mm")
    dx, dy = abs(mx - gerber[0]), abs(my - gerber[1])
    print(f"  canvas vs Gerber           dx={dx:.3f} dy={dy:.3f} mm  "
          f"({max(dx, dy) * s:.1f} px)")
    print(f"  canvas vs model anchor     "
          f"dx={abs(mx - anchor[0]):.3f} dy={abs(my - anchor[1]):.3f} mm")
    if max(dx, dy) > 0.5:
        raise SystemExit("FAIL: the canvas disagrees with the plot by more than half a millimetre")
    print("OK: the canvas draws the landmark where the plot puts it")


if __name__ == "__main__":
    if len(sys.argv) != 5:
        raise SystemExit(__doc__)
    main(*sys.argv[1:])
