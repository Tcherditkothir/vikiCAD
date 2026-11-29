#!/usr/bin/env python3
"""Generate the SB/SC bench fixture as a native KiCad 9 schematic.

Why generated instead of a hand-typed .kicad_sch: the lib_symbols blocks must come
verbatim from the installed KiCad library (Device:C, Device:R), and hand-copying 300
lines of s-expression is a corruption waiting to happen. Re-run this script to rebuild
the fixture; the output is committed so the bench itself needs no KiCad library.

    python3 scripts/fixtures/make-ergo-sb.py > scripts/fixtures/ergo-sb/ergo-sb.kicad_sch
"""
import re
import sys
import uuid

LIB = "/usr/share/kicad/symbols/Device.kicad_sym"


def extract_symbol(text: str, name: str) -> str:
    """Return the balanced (symbol "<name>" ...) block from a .kicad_sym file."""
    start = text.index('(symbol "%s"' % name)
    depth = 0
    i = start
    in_str = False
    while i < len(text):
        ch = text[i]
        if in_str:
            if ch == "\\":
                i += 2
                continue
            if ch == '"':
                in_str = False
        elif ch == '"':
            in_str = True
        elif ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
        i += 1
    raise ValueError("unbalanced symbol block for %s" % name)


def lib_block(text: str, name: str) -> str:
    blk = extract_symbol(text, name)
    # the embedded copy is addressed as "Lib:Name"; sub-units keep their bare names
    return blk.replace('(symbol "%s"' % name, '(symbol "Device:%s"' % name, 1)


def u() -> str:
    return str(uuid.uuid4())


def sym(lib_id, ref, value, x, y, ref_at, val_at):
    return f"""\t(symbol
\t\t(lib_id "{lib_id}")
\t\t(at {x} {y} 0)
\t\t(unit 1)
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
\t\t(dnp no)
\t\t(uuid "{u()}")
\t\t(property "Reference" "{ref}"
\t\t\t(at {ref_at[0]} {ref_at[1]} 0)
\t\t\t(effects
\t\t\t\t(font
\t\t\t\t\t(size 1.27 1.27)
\t\t\t\t)
\t\t\t\t(justify left)
\t\t\t)
\t\t)
\t\t(property "Value" "{value}"
\t\t\t(at {val_at[0]} {val_at[1]} 0)
\t\t\t(effects
\t\t\t\t(font
\t\t\t\t\t(size 1.27 1.27)
\t\t\t\t)
\t\t\t\t(justify left)
\t\t\t)
\t\t)
\t\t(property "Footprint" ""
\t\t\t(at {x} {y} 0)
\t\t\t(effects
\t\t\t\t(font
\t\t\t\t\t(size 1.27 1.27)
\t\t\t\t)
\t\t\t\t(hide yes)
\t\t\t)
\t\t)
\t\t(property "Datasheet" "~"
\t\t\t(at {x} {y} 0)
\t\t\t(effects
\t\t\t\t(font
\t\t\t\t\t(size 1.27 1.27)
\t\t\t\t)
\t\t\t\t(hide yes)
\t\t\t)
\t\t)
\t\t(property "Description" ""
\t\t\t(at {x} {y} 0)
\t\t\t(effects
\t\t\t\t(font
\t\t\t\t\t(size 1.27 1.27)
\t\t\t\t)
\t\t\t\t(hide yes)
\t\t\t)
\t\t)
\t\t(instances
\t\t\t(project "ergo-sb"
\t\t\t\t(path "/{ROOT}"
\t\t\t\t\t(reference "{ref}")
\t\t\t\t\t(unit 1)
\t\t\t\t)
\t\t\t)
\t\t)
\t)"""


def wire(x1, y1, x2, y2):
    return f"""\t(wire
\t\t(pts
\t\t\t(xy {x1} {y1}) (xy {x2} {y2})
\t\t)
\t\t(stroke
\t\t\t(width 0)
\t\t\t(type default)
\t\t)
\t\t(uuid "{u()}")
\t)"""


def junction(x, y):
    return f"""\t(junction
\t\t(at {x} {y})
\t\t(diameter 0)
\t\t(color 0 0 0 0)
\t\t(uuid "{u()}")
\t)"""


def label(text, x, y):
    return f"""\t(label "{text}"
\t\t(at {x} {y} 0)
\t\t(effects
\t\t\t(font
\t\t\t\t(size 1.27 1.27)
\t\t\t)
\t\t\t(justify left bottom)
\t\t)
\t\t(uuid "{u()}")
\t)"""


ROOT = u()

with open(LIB, encoding="utf-8") as fh:
    libtext = fh.read()

CAPS = [("C1", "100n", 50.8), ("C2", "100n", 63.5), ("C3", "100n", 76.2),
        ("C4", "100n", 88.9), ("C5", "100n", 101.6)]
RES = [("R1", "10k", 50.8), ("R2", "10k", 63.5), ("R3", "10k", 76.2),
       ("R4", "10k", 88.9), ("R5", "10k", 101.6)]

body = []
body.append("(lib_symbols")
body.append(lib_block(libtext, "C"))
body.append(lib_block(libtext, "R"))
body.append(")")
for ref, val, x in CAPS:
    body.append(sym("Device:C", ref, val, x, 63.5, (x + 2.54, 62.23), (x + 2.54, 64.77)))
for ref, val, x in RES:
    body.append(sym("Device:R", ref, val, x, 101.6, (x + 2.54, 100.33), (x + 2.54, 102.87)))
# no shared rail: each pin gets a short stub carrying the net label, so the fixture
# has no T-junction to get wrong (a rail would need explicit junction nodes)
for _ref, _val, x in CAPS:
    body.append(wire(x, 59.69, x, 55.88))
    body.append(label("VCC", x, 55.88))
for _ref, _val, x in RES:
    body.append(wire(x, 105.41, x, 109.22))
    body.append(label("GND", x, 109.22))

out = f"""(kicad_sch
\t(version 20250114)
\t(generator "eeschema")
\t(generator_version "9.0")
\t(uuid "{ROOT}")
\t(paper "A4")
\t(title_block
\t\t(title "ergo-sb: 5 condensateurs a revaloriser")
\t)
""" + "\n".join(body) + """
\t(sheet_instances
\t\t(path "/"
\t\t\t(page "1")
\t\t)
\t)
)
"""
sys.stdout.write(out)
