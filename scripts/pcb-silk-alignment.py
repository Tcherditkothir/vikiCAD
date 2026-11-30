#!/usr/bin/env python3
"""Measure the placement of an Altium board's silkscreen text against its Gerber.

The Gerber is the judge: it is what the fab house builds, and it does not move.

    ./scripts/pcb-silk-alignment.py <board.PcbDoc> <overlay.GTO> [<overlay.GBO>]

What it does, in this order (nothing is taken on faith):

  1. reads the board's own silkscreen artwork for the layer (Tracks6 + Arcs6)
     and the plotted artwork of the same layer;
  2. fits the ONE translation between the two frames on that artwork alone
     (the plot origin is board-wide, so the offset found on one layer holds for
     all of them) and prints the residual — it must be ~0;
  3. whatever ink the plot carries that the artwork does not explain is TEXT
     ink, so no glyph model is involved in finding it;
  4. matches each Texts6 record to its ink with the record's own anchor,
     measures the ink's min corner, and reports the distance from it to
       * the component origin — what the pre-fix reader drew, and
       * the Texts6 anchor — what the fixed reader stores.

Fields of a Texts6 record, measured on both S5M0 boards (98 records on PCBA1):
X/Y are ABSOLUTE and anchor the LOWER-LEFT corner of the ink block, `height` is
the cap height in mm, `rotation` is in DEGREES counter-clockwise, and the string
is sub-record 2 (`u8` length, then the characters).

Requires: python3 and 7z (to read the MS-CFB streams). Read-only throughout.
"""
import json
import math
import os
import struct
import subprocess
import sys
import tempfile

K = 0.0254 * 1e-4          # Altium internal unit (1/10 000 mil) -> mm
ASPECT = 0.62             # TextEntity::kCharAspect, for the "before" block only


# ----------------------------------------------------------------- the Gerber
class Stroke:
    __slots__ = ('pts', 'width')

    def __init__(self, pts, width):
        self.pts = pts
        self.width = width


def parse_gerber(path):
    txt = open(path, 'r', errors='replace').read().replace('\r', '')
    import re
    m = re.search(r'%FSLAX(\d)(\d)Y(\d)(\d)\*%', txt)
    dec = int(m.group(2)) if m else 5
    m = re.search(r'%MO(IN|MM)\*%', txt)
    scale = 25.4 if (m and m.group(1) == 'IN') else 1.0
    unit = scale / (10 ** dec)
    ap = 0.0
    apertures = {}
    for a in re.finditer(r'%ADD(\d+)([A-Za-z0-9_]+),([-0-9.]+)\*%', txt):
        apertures[int(a.group(1))] = float(a.group(3)) * scale
    out = []
    x = y = 0.0
    interp = 1
    body = re.sub(r'%[^%]*%', '', txt)
    for raw in body.split('*'):
        w = raw.strip()
        if not w or w.startswith('G04'):
            continue
        words = re.findall(r'([GDMXYIJ])([-+]?\d+)', w)
        if not words:
            continue
        g = d = None
        nx, ny, i, j = x, y, 0.0, 0.0
        for letter, val in words:
            if letter == 'G':
                g = int(val)
            elif letter == 'D':
                d = int(val)
            elif letter == 'X':
                nx = int(val) * unit
            elif letter == 'Y':
                ny = int(val) * unit
            elif letter == 'I':
                i = int(val) * unit
            elif letter == 'J':
                j = int(val) * unit
        if g in (1, 2, 3):
            interp = g
            continue
        if g in (36, 37, 70, 71, 74, 75):
            continue
        if d is not None and d >= 10:
            ap = apertures.get(d, ap)
            continue
        if d == 2:
            x, y = nx, ny
            continue
        if d == 3:
            out.append(Stroke([(x, y), (x, y)], ap))
            x, y = nx, ny
            continue
        if d == 1:
            if interp == 1 or (abs(i) < 1e-12 and abs(j) < 1e-12):
                out.append(Stroke([(x, y), (nx, ny)], ap))
            else:  # an arc, as the 24 chords the plot itself is drawn with
                cx, cy = x + i, y + j
                r = math.hypot(i, j)
                a0 = math.atan2(y - cy, x - cx)
                a1 = math.atan2(ny - cy, nx - cx)
                if interp == 3:
                    while a1 <= a0:
                        a1 += 2 * math.pi
                else:
                    while a1 >= a0:
                        a1 -= 2 * math.pi
                n = max(4, int(abs(a1 - a0) / (math.pi / 24)) + 1)
                pts = [(x, y)]
                for k in range(1, n + 1):
                    a = a0 + (a1 - a0) * k / n
                    pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
                out.append(Stroke(pts, ap))
            x, y = nx, ny
            continue
        x, y = nx, ny
    return out


# -------------------------------------------------------------- the PcbDoc
def extract_streams(board, wanted):
    """Reads MS-CFB streams by full path ('Texts6/Data') through 7z."""
    tmp = tempfile.mkdtemp(prefix='silk-')
    subprocess.run(['7z', 'x', '-y', '-o' + tmp, board],
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    out = {}
    for path in wanted:
        storage, _, name = path.partition('/')
        full = os.path.join(tmp, storage, name) if name else os.path.join(tmp, storage)
        out[path] = open(full, 'rb').read() if os.path.exists(full) else None
    return out


def subrecords(data):
    """(record type, sub-record) pairs of a length-prefixed record stream."""
    off = 0
    while off < len(data):
        kind = data[off]
        off += 1
        ln = struct.unpack_from('<I', data, off)[0]
        yield kind, data[off + 4:off + 4 + ln]
        off += 4 + ln


def parse_components(blob):
    comps = []
    off = 0
    while off + 4 <= len(blob):
        ln = struct.unpack_from('<I', blob, off)[0]
        rec = blob[off + 4:off + 4 + ln]
        off += 4 + ln
        nul = rec.find(b'\0')
        kv = {}
        for f in (rec[:nul] if nul >= 0 else rec).split(b'|'):
            i = f.find(b'=')
            if i > 0:
                kv[f[:i].decode('latin1')] = f[i + 1:].decode('latin1')

        def mm(s):
            s = (s or '').strip().lower()
            if s.endswith('mil'):
                return float(s[:-3]) * 0.0254
            if s.endswith('in'):
                return float(s[:-2]) * 25.4
            if s.endswith('mm'):
                return float(s[:-2])
            return float(s)

        comps.append(dict(des=kv.get('SOURCEDESIGNATOR', ''), x=mm(kv.get('X')),
                          y=mm(kv.get('Y')), layer=kv.get('LAYER', '')))
    return comps


def parse_texts(blob, comps):
    texts = []
    off = 0
    while off < len(blob):
        kind = blob[off]
        off += 1
        l1 = struct.unpack_from('<I', blob, off)[0]
        s1 = blob[off + 4:off + 4 + l1]
        off += 4 + l1
        l2 = struct.unpack_from('<I', blob, off)[0]
        s2 = blob[off + 4:off + 4 + l2]
        off += 4 + l2
        if kind != 5 or len(s1) < 40:
            continue
        n = s2[0] if s2 else 0
        texts.append(dict(
            layer=s1[0], comp=struct.unpack_from('<H', s1, 7)[0],
            x=struct.unpack_from('<i', s1, 13)[0] * K,
            y=struct.unpack_from('<i', s1, 17)[0] * K,
            h=struct.unpack_from('<i', s1, 21)[0] * K,
            rot=struct.unpack_from('<d', s1, 27)[0],
            mir=s1[35],
            kind='designator' if len(s1) >= 123 and s1[41] else
                 ('comment' if len(s1) >= 123 and s1[40] else 'free'),
            txt=s2[1:1 + n].decode('cp1252', 'replace')))
    for t in texts:
        t['comp_des'] = comps[t['comp']]['des'] if 0 <= t['comp'] < len(comps) else ''
        t['comp_xy'] = (comps[t['comp']]['x'], comps[t['comp']]['y']) if 0 <= t['comp'] < len(comps) else (0.0, 0.0)
    return texts


def artwork(blob_tracks, blob_arcs, layer):
    segs = []
    for kind, s in subrecords(blob_tracks):
        if len(s) >= 33 and s[0] == layer:
            ax, ay = struct.unpack_from('<ii', s, 13)
            bx, by = struct.unpack_from('<ii', s, 21)
            segs.append(((ax * K, ay * K), (bx * K, by * K)))
    if blob_arcs:
        for kind, s in subrecords(blob_arcs):
            if len(s) < 45 or s[0] != layer:
                continue
            cx, cy = struct.unpack_from('<ii', s, 13)
            r = struct.unpack_from('<i', s, 21)[0] * K
            a0 = struct.unpack_from('<d', s, 25)[0]
            a1 = struct.unpack_from('<d', s, 33)[0]
            sweep = a1 - a0                      # DEGREES in the file
            if sweep <= 0.0:
                sweep += 360.0
            pts = [(cx * K + r * math.cos(math.radians(a0 + sweep * i / 32)),
                    cy * K + r * math.sin(math.radians(a0 + sweep * i / 32)))
                   for i in range(33)]
            segs += [(pts[i], pts[i + 1]) for i in range(32)]
    return segs


# ---------------------------------------------------------------- geometry
def seg_dist(p, a, b):
    ax, ay = a
    bx, by = b
    px, py = p
    dx, dy = bx - ax, by - ay
    ll = dx * dx + dy * dy
    t = 0.0 if ll == 0 else max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / ll))
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))


def near_seg(p, segs, cut=50.0):
    best = cut
    for a, b in segs:
        d = seg_dist(p, a, b)
        if d < best:
            best = d
            if d < 1e-9:
                return 0.0
    return best


def fit_offset(art, strokes):
    """Translation PcbDoc -> plot, fitted on the artwork alone."""
    p0 = max(art, key=lambda s: math.hypot(s[1][0] - s[0][0], s[1][1] - s[0][1]))
    gsegs = [(st.pts[i], st.pts[i + 1]) for st in strokes for i in range(len(st.pts) - 1)]
    g0 = max(gsegs, key=lambda s: math.hypot(s[1][0] - s[0][0], s[1][1] - s[0][1]))
    dx, dy = g0[0][0] - p0[0][0], g0[0][1] - p0[0][1]
    mids = [((a[0] + b[0]) / 2, (a[1] + b[1]) / 2) for a, b in art]

    def score(cx, cy):
        return sum(near_seg((p[0] + cx, p[1] + cy), gsegs) for p in mids) / max(1, len(mids))

    s0 = score(dx, dy)
    for step in (0.5, 0.1, 0.02, 0.004):
        moved = True
        while moved:
            moved = False
            for ddx in (-step, 0.0, step):
                for ddy in (-step, 0.0, step):
                    s = score(dx + ddx, dy + ddy)
                    if s < s0 - 1e-12:
                        s0, dx, dy, moved = s, dx + ddx, dy + ddy, True
    return dx, dy, s0


def ink_of(strokes, art, off, tol=0.10):
    dx, dy = off
    out = []
    for st in strokes:
        for i in range(len(st.pts) - 1):
            p = ((st.pts[i][0] + st.pts[i + 1][0]) / 2 - dx,
                 (st.pts[i][1] + st.pts[i + 1][1]) / 2 - dy)
            if near_seg(p, art) > tol:
                out.append(((st.pts[i][0] - dx, st.pts[i][1] - dy),
                            (st.pts[i + 1][0] - dx, st.pts[i + 1][1] - dy)))
    return out


def measure(ink, t):
    """The text's own ink, from its recorded anchor; local extents in return."""
    w_pred = 0.88 * len(t['txt']) * t['h']
    a = math.radians(t['rot'])
    ca, sa = math.cos(a), math.sin(a)
    lo, hi = (-w_pred - 0.22, 0.22) if t['mir'] else (-0.22, w_pred + 0.22)
    us, vs = [], []
    for pa, pb in ink:
        mx, my = (pa[0] + pb[0]) / 2 - t['x'], (pa[1] + pb[1]) / 2 - t['y']
        u, v = mx * ca + my * sa, -mx * sa + my * ca
        if lo <= u <= hi and -0.22 <= v <= t['h'] * 1.15 + 0.25:
            us.append(u)
            vs.append(v)
    if not us:
        return None
    w, hh = max(us) - min(us), max(vs) - min(vs)
    if not (0.45 * w_pred <= w <= 1.5 * w_pred and 0.55 * t['h'] <= hh <= 1.65 * t['h']):
        return None
    u_ref = max(us) if t['mir'] else min(us)
    return (t['x'] + u_ref * ca - min(vs) * sa, t['y'] + u_ref * sa + min(vs) * ca)


def stat(v):
    v = sorted(v)
    return (sum(v) / len(v), v[len(v) // 2], v[-1]) if v else (0.0, 0.0, 0.0)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    board, gto = argv[1], argv[2]
    gbo = argv[3] if len(argv) > 3 else None
    st = extract_streams(board, ['Components6/Data', 'Texts6/Data', 'Tracks6/Data', 'Arcs6/Data'])
    if st['Texts6/Data'] is None:
        print('%s has no Texts6 stream' % board)
        return 1
    comps = parse_components(st['Components6/Data'])
    texts = parse_texts(st['Texts6/Data'], comps)
    art33 = artwork(st['Tracks6/Data'], st['Arcs6/Data'], 33)
    g33 = parse_gerber(gto)
    off = fit_offset(art33, g33)
    print('%s: %d components, %d texts; plot origin dx=%.4f dy=%.4f mm, '
          'artwork residual %.5f mm' % (os.path.basename(board), len(comps), len(texts),
                                        off[0], off[1], off[2]))
    inks = {33: ink_of(g33, art33, off[:2])}
    if gbo:
        art34 = artwork(st['Tracks6/Data'], st['Arcs6/Data'], 34)
        inks[34] = ink_of(parse_gerber(gbo), art34, off[:2])

    rows = []
    for t in texts:
        if t['layer'] not in inks:
            continue
        corner = measure(inks[t['layer']], t)
        if corner is None:
            continue
        t['corner'] = corner
        t['before'] = t['comp_xy']
        t['err_before'] = math.hypot(corner[0] - t['comp_xy'][0], corner[1] - t['comp_xy'][1])
        t['err_after'] = math.hypot(corner[0] - t['x'], corner[1] - t['y'])
        rows.append(t)

    des = [r for r in rows if r['kind'] == 'designator']
    print('  textes localisés au Gerber : %d (désignateurs %d, commentaires %d, libres %d)'
          % (len(rows), len(des), sum(1 for r in rows if r['kind'] == 'comment'),
             sum(1 for r in rows if r['kind'] == 'free')))
    for label, pop in (('tous', rows), ('désignateurs', des)):
        for name, key in (('avant (origine du composant)', 'err_before'),
                          ('après (ancre Texts6)', 'err_after')):
            m, med, mx = stat([r[key] for r in pop])
            print('  écart %-28s %-10s n=%3d moyenne %.3f médiane %.3f max %.3f mm'
                  % (name, label, len(pop), m, med, mx))

    des.sort(key=lambda r: -r['err_before'])
    print('\n| texte | couche | ancre Texts6 | coin d\'encre (Gerber) | rendu AVANT | écart avant '
          '| rendu APRÈS | écart après | h | rot |')
    print('|---|---|---|---|---|---|---|---|---|---|')
    for r in des[:max(10, int(os.environ.get('ROWS', '12')))]:
        print('| %s | %d | (%.3f, %.3f) | (%.3f, %.3f) | (%.3f, %.3f) | %.3f | (%.3f, %.3f) '
              '| %.3f | %.2f | %d° |'
              % (r['txt'], r['layer'], r['x'], r['y'], r['corner'][0], r['corner'][1],
                 r['before'][0], r['before'][1], r['err_before'],
                 r['x'], r['y'], r['err_after'], r['h'], r['rot']))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
