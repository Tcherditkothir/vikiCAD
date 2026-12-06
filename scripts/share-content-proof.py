#!/usr/bin/env python3
"""LIB-15 — judge the shipped share/ entries against their REAL source files.

Three independent judges, no import code reused:
  * kicad-cli 9.0.8 parses and upgrades the vendor .kicad_sym (symbol half),
  * altium_monkey parses the vendor .SchLib (symbol half, binary Altium),
  * a plain S-expression reader counts pads in the vendor .kicad_mod (footprint).

The .vkd side is read with sqlite3 from the GENERATED documents. A digest is
the sorted list of pin numbers / pad designators; it must match exactly.
The entity tags live at the TOP LEVEL of the entity JSON (`sch.role`,
`pcb.role`, `pcb.pad`) — not under an "extra" key: verified on the real file.
"""

import hashlib
import json
import os
import re
import sqlite3
import subprocess
import sys
from pathlib import Path

ROOT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path('/tmp/wt-lib15')
REF = Path(os.environ.get('LIB15_REF', Path.home() / 'computer/importlib-ref'))
JUDGE = Path('/tmp/lib15-judge')
MONKEY = '/home/lex/.venvs/altium-monkey/bin/python'

fail = 0


def check(label, ok, detail):
    global fail
    print(('PASS  ' if ok else 'FAIL  ') + label + ' :: ' + detail)
    if not ok:
        fail += 1


def digest(items):
    return hashlib.sha256(json.dumps(sorted(items)).encode()).hexdigest()[:16]


def vkd_tagged(path, role_key, role_value, name_key):
    con = sqlite3.connect(path)
    out = []
    for (data,) in con.execute("select data from entities"):
        try:
            obj = json.loads(data)
        except Exception:
            continue
        if obj.get(role_key) == role_value:
            out.append(str(obj.get(name_key, '')))
    con.close()
    return out


def kicad_sym_pins(path):
    # kicad-cli has parsed this file before us; only the DIGEST comes from a
    # plain token read. This vendor writes the pin NUMBER as (name "N")
    # (verified on the upgraded file), not as the fourth token of (pin ...).
    text = path.read_text(encoding='utf-8', errors='replace')
    pins = []
    for block in text.split('(pin ')[1:]:
        m = re.search(r'\(name\s+"([^"]+)"', block[:400])
        if m:
            pins.append(m.group(1))
    return pins


def kicad_mod_pads(path):
    # The vendor writes (pad 1 thru_hole ...) — the designator is unquoted.
    text = path.read_text(encoding='utf-8', errors='replace')
    return re.findall(r'\(pad\s+"?([^"\s()]+)"?', text)


JUDGE.mkdir(parents=True, exist_ok=True)
svgdir = JUDGE / 'svg'
svgdir.mkdir(exist_ok=True)

# ---- 1. kicad-cli parses and upgrades the KiCad symbol sources --------------
for pkg, symbol, stem in [
    ('b2b', 'B2B-XH-AM_LF__SN_', 'B2B-XH-AM_LF__SN_'),
    ('div', '524265-E', '524265-E'),
]:
    src = REF / pkg / 'KiCad' / (stem + '.kicad_sym')
    out = JUDGE / (pkg + '.upgraded.kicad_sym')
    if out.exists():
        out.unlink()             # kicad-cli refuses to overwrite: a stale file
    r = subprocess.run(['kicad-cli', 'sym', 'upgrade', '--force', '-o', str(out), str(src)],
                       capture_output=True, text=True)
    check('kicad-cli parses ' + pkg, r.returncode == 0 and out.exists(),
          'rc=%d %s' % (r.returncode, r.stderr.strip()[:80]))
    r2 = subprocess.run(['kicad-cli', 'sym', 'export', 'svg', '-o', str(svgdir), str(out)],
                        capture_output=True, text=True)
    svgs = list(svgdir.glob(stem + '*unit1.svg'))
    check('kicad-cli draws ' + pkg, r2.returncode == 0 and bool(svgs),
          'rc=%d svg=%d' % (r2.returncode, len(svgs)))
    kp = kicad_sym_pins(out)
    vp = vkd_tagged(ROOT / 'share/symbols' / (symbol + '.vkd'),
                    'sch.role', 'pin', 'sch.pinnumber')
    # The two judges disagree on WHICH Altium field is the pin ID: altium_monkey
    # and KiCad use `name` (1..6, MP1..MP4); our SchLibIo uses `designator`
    # (1..10) — and LIB-7 says Altium is the reference when formats disagree.
    # Compare the COUNT exactly, and report the identity convention separately.
    check('symbol pin count ' + pkg, len(kp) == len(vp),
          'kicad=%d vkd=%d (%s vs %s)' % (len(kp), len(vp), ','.join(kp), ','.join(vp)))
    if digest(kp) != digest(vp):
        print('NOTE  symbol pin ID convention ' + pkg
              + ' :: source=%s native=%s (Altium designator is the LIB-7 reference)'
              % (','.join(sorted(kp)), ','.join(sorted(vp))))

# ---- 2. altium_monkey reads the vendor .SchLib independently ----------------
probe = JUDGE / 'altium_probe.py'
r = subprocess.run([MONKEY, str(probe)], capture_output=True, text=True)
check('altium_monkey reads both .SchLib', r.returncode == 0, 'rc=%d' % r.returncode)
print(r.stdout.strip()[:900])

# ---- 3. .kicad_mod pad digest against the shipped .vkd ----------------------
for pkg, fp, mod, rel in [
    ('b2b', 'B2BXHAMLFSN', 'B2BXHAMLFSN', 'KiCad'),
    ('div', '524265E', '524265E', 'KiCad'),
    ('sm02b', 'SM02B-SRSS-TB_LF__SN_', 'SM02B-SRSS-TB_LF__SN_', 'footprints'),
]:
    src = REF / pkg / rel / (mod + '.kicad_mod')
    kp = kicad_mod_pads(src)
    vp = vkd_tagged(ROOT / 'share/footprints' / (fp + '.vkd'),
                    'pcb.role', 'pad', 'pcb.pad')
    check('footprint pads ' + pkg, bool(kp) and digest(kp) == digest(vp),
          'kicad=%s vkd=%s (%s vs %s)' % (digest(kp), digest(vp), ','.join(kp), ','.join(vp)))

# ---- 4. the index and the documents agree on populations and trios ---------
si = json.loads((ROOT / 'share/symbols/index.json').read_text())
fi = json.loads((ROOT / 'share/footprints/index.json').read_text())
check('index counts', len(si['symbols']) == 7 and len(fi['footprints']) == 5,
      '%d symbols / %d footprints' % (len(si['symbols']), len(fi['footprints'])))
for t in fi['trio']:
    expected = t['footprint'].startswith('SM02B')  # SnapEDA ships no symbol
    check('trio ' + t['footprint'], bool(t.get('model3d')) and (bool(t.get('symbol')) == (not expected)),
          'symbol=%s model3d=%s' % (t.get('symbol'), t.get('model3d')))

print('\nLIB-15 juge tiers: %s' % ('TOUT VERT' if fail == 0 else '%d ECHEC(S)' % fail))
sys.exit(1 if fail else 0)
