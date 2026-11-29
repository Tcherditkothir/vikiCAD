#!/usr/bin/env python3
"""Compare two netlists NET-FOR-NET, across formats.

The card for S4 asks for a diff between vikiCAD's export and the netlist a
THIRD PARTY builds from the same design. This script is that referee, and it
shares no code with vikiCAD: it parses the two file formats directly.

  Protel/Altium `.NET`  --  [Components] / [Designators] / [Nets] sections,
                            one `NET|REF-PIN|REF-PIN` line per net.
  KiCad s-expression    --  `(export (version "E") ... (nets (net (name ..)
                            (node (ref ..) (pin ..)))))`, the format
                            `kicad-cli sch export netlist` writes.

Comparison is by MEMBERSHIP, not by name: a net is identified by the set of
(designator, pin) it contains, and the names are compared afterwards. That is
the right order because two tools legitimately disagree on the NAME of an
unnamed net (`NetC1` vs `Net-(R1-Pad2)` vs ``), and a diff that drowns in those
would hide a real missing connection. KiCad's local-label prefix `/` is
stripped, since it is a namespace, not a name.

Usage:  netlist-diff.py A B [--verbose]
Exit:   0 identical, 1 differences found, 2 usage/parse error.
"""
import re
import sys


def parse_protel(path):
    nets = {}
    comps = {}
    section = None
    with open(path, encoding="utf-8", errors="replace") as fh:
        for raw in fh:
            line = raw.strip()
            if not line:
                continue
            if line.startswith("["):
                section = line.strip("[]").lower()
                continue
            if section == "components":
                ref, _, fp = line.partition("|")
                comps[ref] = fp
            elif section == "nets":
                fields = line.split("|")
                name, members = fields[0], fields[1:]
                pins = set()
                for m in members:
                    ref, _, pin = m.rpartition("-")
                    if not ref or not pin:
                        raise SystemExit(f"{path}: malformed pin '{m}' in net '{name}'")
                    pins.add((ref, pin))
                if pins:
                    nets.setdefault(frozenset(pins), []).append(name)
    return nets, comps


def _tokens(text):
    return re.findall(r'\(|\)|"(?:[^"\\]|\\.)*"|[^\s()"]+', text)


def _tree(tokens):
    stack = [[]]
    for tok in tokens:
        if tok == "(":
            stack.append([])
        elif tok == ")":
            done = stack.pop()
            stack[-1].append(done)
        else:
            if tok.startswith('"'):
                tok = tok[1:-1].replace('\\"', '"').replace("\\\\", "\\")
            stack[-1].append(tok)
    return stack[0]


def _find(node, key):
    return [k for k in node if isinstance(k, list) and k and k[0] == key]


def _get(node, key, index=1):
    for k in _find(node, key):
        if len(k) > index:
            return k[index]
    return ""


def parse_kicad(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        tree = _tree(_tokens(fh.read()))
    if not tree or not isinstance(tree[0], list):
        raise SystemExit(f"{path}: not a s-expression netlist")
    root = tree[0]
    comps = {}
    for comps_node in _find(root, "components"):
        for comp in _find(comps_node, "comp"):
            comps[_get(comp, "ref")] = _get(comp, "footprint")
    nets = {}
    for nets_node in _find(root, "nets"):
        for net in _find(nets_node, "net"):
            name = _get(net, "name")
            pins = set()
            for node in _find(net, "node"):
                pins.add((_get(node, "ref"), _get(node, "pin")))
            if pins:
                nets.setdefault(frozenset(pins), []).append(name)
    return nets, comps


def load(path):
    # Sniff the CONTENT, not the extension: `kicad-cli` writes its s-expression
    # netlist to whatever `-o` name it is given, and a `.net` file is as often
    # KiCad's as Protel's.
    with open(path, encoding="utf-8", errors="replace") as fh:
        while True:
            ch = fh.read(1)
            if not ch:
                break
            if ch.strip():
                break
    if ch == "(":
        return parse_kicad(path)
    return parse_protel(path)


def canon_name(name):
    name = name.strip()
    while name.startswith("/"):
        name = name[1:]
    return name


def describe(pins):
    return " ".join(f"{r}-{p}" for r, p in sorted(pins))


def main(argv):
    verbose = "--verbose" in argv
    args = [a for a in argv[1:] if not a.startswith("--")]
    if len(args) != 2:
        print(__doc__)
        return 2
    a_path, b_path = args
    a_nets, a_comps = load(a_path)
    b_nets, b_comps = load(b_path)

    problems = []

    only_a = [p for p in a_nets if p not in b_nets]
    only_b = [p for p in b_nets if p not in a_nets]
    for pins in sorted(only_a, key=lambda s: sorted(s)):
        problems.append(f"net only in {a_path}: {describe(pins)} "
                        f"(name {a_nets[pins][0]!r})")
    for pins in sorted(only_b, key=lambda s: sorted(s)):
        problems.append(f"net only in {b_path}: {describe(pins)} "
                        f"(name {b_nets[pins][0]!r})")

    renamed = 0
    for pins, names in sorted(a_nets.items(), key=lambda kv: sorted(kv[0])):
        if pins not in b_nets:
            continue
        if {canon_name(n) for n in names} != {canon_name(n) for n in b_nets[pins]}:
            renamed += 1
            if verbose:
                problems.append(
                    f"same pins, different name: {describe(pins)} — "
                    f"{names[0]!r} vs {b_nets[pins][0]!r}")

    refs_a, refs_b = set(a_comps), set(b_comps)
    for ref in sorted(refs_a - refs_b):
        problems.append(f"component only in {a_path}: {ref}")
    for ref in sorted(refs_b - refs_a):
        problems.append(f"component only in {b_path}: {ref}")

    pins_a = sum(len(p) for p in a_nets)
    pins_b = sum(len(p) for p in b_nets)
    print(f"A: {a_path}: {len(a_comps)} component(s), {len(a_nets)} net(s), {pins_a} pin(s)")
    print(f"B: {b_path}: {len(b_comps)} component(s), {len(b_nets)} net(s), {pins_b} pin(s)")
    print(f"nets with the same members but another name: {renamed}")
    if problems:
        for line in problems:
            print("  DIFF", line)
        print(f"RESULT: {len(problems)} difference(s)")
        return 1
    print("RESULT: identical net-for-net (membership, then names)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
