#!/usr/bin/env bash
# pcbdoc-write-proof.sh — PCB-A2's proof, replayable, on the two real boards.
#
# The claim, in the card's order:
#
#   1. ROUND TRIP À L'IDENTIQUE. EXPORTPCBDOC rewrites the .PcbDoc the document
#      came from; re-imported, it yields the SAME document digest (entities,
#      tags, nets, rules, classes, component table) and the SAME Gerbers.
#      Judged twice, by two things that are not vikiCAD's reader:
#        * 7-Zip extracts both containers and every stream is compared
#          byte-for-byte (107 streams on PCBA1, 109 on PCBB1);
#        * the Gerber kit exported from the rewritten board is diffed against
#          the kit exported from the original, file by file.
#      And the source file is hashed before/after: an export never writes over
#      the board it read.
#   2. ÉCRITURE DES MODIFICATIONS. A real gesture (PCBTRACKMOVE, on a point that
#      is ON the format's grid) is exported, and the re-imported file hashes to
#      the SAME digest as the edited document — the gesture survived the disk.
#   3. RECORDS CRÉÉS ET SUPPRIMÉS, and the part's ORIGIN with them:
#        * PCBROUTE lays 3 segments → EXPORTPCBDOC creates 3 records, the storage
#          Header follows, PCBDRC stays at 0 violation, and the re-imported board
#          holds the same entities (judged on the file's own grid: the .PcbDoc
#          stores integers of 1/10 000 mil, so a route width taken from a rule in
#          mm reads back within half a unit of where the document had it);
#        * PCBTRACKDEL NET NetD10_1 removes 2 records, the re-import hashes to the
#          SAME content digest, and the net comes back in PCBRATSNEST with the
#          same edge (2 pads, 2 islands, 1 edge) on both sides;
#        * REPOSITION of R104 by 1 mil: the Components6 X text in the FILE moves by
#          exactly 1.0000 mil, Y does not move, and the re-imported board holds the
#          same entities on the grid.
#      `7z` re-reads the written container and each storage's Header is compared
#      with the records it holds — the container states its own count.
#   4. REFUS NOM MÉ. A board claiming another version ("PCB 5.1 Binary File")
#      is refused by name and writes no file; an export onto its own source is
#      refused.
#   5. CLASSES6 (PCB-WDOC2). `PCBCLASS ADD "All Nets" GND` — the built-in net
#      class carries NO member in the file, so the M block must be INSERTED
#      before the '|SELECTED=' anchor Altium writes. Judged on the FILE: exactly
#      one record moved, its member keys are the only difference, 106 of 107
#      streams unchanged; then the design sha256 is compared before/after the
#      disk.
#   6. NETS6 ET L'INDEX DE NET DES PASTILLES (PCB-WDOC2). The sheet has 36 nets,
#      the board 32: `ECO APPLY net.add:…` assigns nets the FILE never had. The
#      export must APPEND their records (Header follows, no existing record
#      moves, no donor's width table) AND rewrite the pad's own index — judged
#      on the FILE's bytes and on the re-import (same pads on the same nets,
#      same content digest). SKIPPED when the schematic kit is absent.
#
# Then `gerber-ref-diff.sh` is replayed (VIKICAD_SKIP_REFDIFF=1 to skip): the
# visual reference diff of the kits against gerbv must stay green.
#
# Usage, from the repository root:
#   bash scripts/pcbdoc-write-proof.sh
#   xvfb-run -a env QT_QPA_PLATFORM=xcb bash scripts/pcbdoc-write-proof.sh   (refdiff stage)
#
# Environment:
#   VIKICAD_PCB_REF     directory holding the two .PcbDoc files (default ~/computer/pcbdoc-ref)
#   VIKICAD_SKIP_REFDIFF=1   skip the gerber-ref-diff stage
#   VIKICAD_KEEP_PROOF=<dir>   keep the exported files there for inspection
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/build/debug/cli/vikicad-cli"
REF="${VIKICAD_PCB_REF:-$HOME/computer/pcbdoc-ref}"
SCH="${VIKICAD_SCH_REF:-$HOME/computer/sch-ref}"
BOARDS=(S5M0PCBA1 S5M0PCBB1)
TMP="$(mktemp -d /tmp/vikicad-pcbdoc-write.XXXXXX)"

cleanup() {
    if [[ -n "${VIKICAD_KEEP_PROOF:-}" ]]; then
        mkdir -p "$VIKICAD_KEEP_PROOF"
        cp -f "$TMP"/*.PcbDoc "$TMP"/*.vkd "$VIKICAD_KEEP_PROOF"/ 2>/dev/null
        echo "pcbdoc-write-proof: files kept in $VIKICAD_KEEP_PROOF"
    fi
    rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

FAILS=0
pass() { echo "PASS  $*"; }
fail() { echo "FAIL  $*"; FAILS=$((FAILS + 1)); }
die() { fail "$1"; echo; echo "pcbdoc-write-proof: stopping on the first structural failure"; exit 1; }

[[ -x "$CLI" ]] || { echo "missing $CLI — build the debug tree first"; exit 2; }
for b in "${BOARDS[@]}"; do
    [[ -f "$REF/$b.PcbDoc" ]] || { echo "SKIP: $REF/$b.PcbDoc absent"; exit 0; }
done

# The document digest (io/QueryJson.cpp): the state a save/undo round trip is
# judged on. Nothing in this script compares counts instead of it.
digest() { "$CLI" query "$1" --digest 2>/dev/null | sed -n 's/.*"digest":"\([a-f0-9]*\)".*/\1/p'; }
# The CONTENT digest: same entities, whatever their ids and order — what an added
# or deleted object legitimately changes (io/QueryJson.cpp).
cdigest() { "$CLI" query "$1" --content-digest 2>/dev/null | sed -n 's/.*"contentDigest":"\([a-f0-9]*\)".*/\1/p'; }
sha() { sha256sum "$1" | cut -d' ' -f1; }

# ---------------------------------------------------------------------------
# The three helpers the create/delete/move stages need, in python because they
# read the CLI's own JSON (no second implementation of the board in this script).
# ---------------------------------------------------------------------------

# Is the board the same at the resolution the FILE can hold? (integers of
# 1/10 000 mil; the internal layer id and the entity ids are not identity)
cat > "$TMP/ents_equal.py" <<'PY'
import json, sys
U = 0.0254 * 1e-4
def snap(v):
    if isinstance(v, bool): return v
    if isinstance(v, (int, float)): return round(v / U)
    if isinstance(v, dict): return {k: snap(x) for k, x in v.items() if k not in ("id", "layer")}
    if isinstance(v, list): return [snap(x) for x in v]
    return v
def load(p):
    return sorted(json.dumps(snap(e), sort_keys=True)
                  for e in json.load(open(p))["result"]["entities"])
a, b = load(sys.argv[1]), load(sys.argv[2])
if a == b:
    print("%d entit(ies), same content on the file's own grid" % len(a)); sys.exit(0)
sa, sb = set(a), set(b)
oa = [x for x in a if x not in sb]; ob = [x for x in b if x not in sa]
print("DIFFERENT: %d vs %d entit(ies); %d only in A, %d only in B" % (len(a), len(b), len(oa), len(ob)))
for x in oa[:4]: print("  only-in-A", x[:300])
for x in ob[:4]: print("  only-in-B", x[:300])
sys.exit(1)
PY

# Each storage's Header against the records its Data actually holds.
cat > "$TMP/records_vs_header.py" <<'PY'
import os, struct, sys
d, names = sys.argv[1], sys.argv[2:]
out, bad = [], False
for n in names:
    data = os.path.join(d, n, "Data")
    head = os.path.join(d, n, "Header")
    if not os.path.exists(data) or not os.path.exists(head):
        continue
    raw = open(head, "rb").read()
    stated = struct.unpack("<I", raw[:4])[0] if len(raw) >= 4 else -1
    blob, off, count = open(data, "rb").read(), 0, 0
    try:
        while off < len(blob):
            # Tracks6/Vias6/Arcs6/Fills6: u8 type + u32 length + body
            t = blob[off]; off += 1
            ln = 0
            for i in range(4):
                ln |= blob[off + i] << (8 * i)
            off += 4 + ln
            count += 1
            if t not in (1, 3, 4, 6):
                raise ValueError("unexpected record type %d" % t)
    except Exception as e:  # noqa: BLE001 — a framing this check does not know
        out.append("%s: cannot frame (%s)" % (n, e)); bad = True; continue
    out.append("%s %d record(s), Header says %d" % (n, count, stated))
    if count != stated or off != len(blob):
        bad = True
print("; ".join(out))
sys.exit(1 if bad else 0)
PY

# A free end of a netted top-layer track with a straight 3-hop corridor: the
# start a PCBROUTE can lay without leaving the clearance rule.
cat > "$TMP/pick_route.py" <<'PY'
import json, sys
ents = json.load(open(sys.argv[1]))["result"]["entities"]
u = 0.0254 * 1e-4
LAYER, STEP, HOPS, MARGIN = 1, 1000, 3, 0.2   # 10 mil hops, 0.2 mm of air
def obstacles(net):
    out = []
    for e in ents:
        role = e.get("pcb.role")
        if role not in ("pad", "track", "arc", "fill", "via") or e.get("pcb.net") == net:
            continue
        if e.get("pcb.layer") != LAYER and role != "via":
            continue
        b = e.get("bounds")
        if b: out.append(b)
    return out
def clear(p, boxes):
    return not any(b[0]-MARGIN <= p[0] <= b[2]+MARGIN and b[1]-MARGIN <= p[1] <= b[3]+MARGIN
                   for b in boxes)
def clear_seg(a, b, boxes):
    return all(clear((a[0]+(b[0]-a[0])*i/8.0, a[1]+(b[1]-a[1])*i/8.0), boxes) for i in range(9))
for e in ents:
    g = e.get("geom", {})
    if e.get("pcb.role") != "track" or not g.get("vertices") or len(g["vertices"]) != 2:
        continue
    net = e.get("pcb.net")
    if not net or e.get("pcb.layer") != LAYER:
        continue
    boxes = obstacles(net)
    for k in (0, 1):
        p = g["vertices"][k]
        start = (round(p[0]/u)*u, round(p[1]/u)*u)
        if not clear(start, boxes):
            continue
        for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            pts, ok = [start], True
            for h in range(1, HOPS+1):
                q = (round(start[0]/u)*u + dx*h*STEP*u, round(start[1]/u)*u + dy*h*STEP*u)
                if not clear_seg(pts[-1], q, boxes): ok = False; break
                pts.append(q)
            if ok:
                print(" ".join("%.12f,%.12f" % pt for pt in pts)); sys.exit(0)
sys.exit(1)
PY

# The anchor of a component (the pad-bbox centre the editor places by) + 1 mil,
# as a point the REPOSITION grammar takes.
cat > "$TMP/anchor_plus_mil.py" <<'PY'
import json, sys
ents = json.load(open(sys.argv[1]))["result"]["entities"]
ref = sys.argv[2]
bs = [e["bounds"] for e in ents if e.get("pcb.comp") == ref and e.get("pcb.role") == "pad"]
if not bs: sys.exit(1)
x0 = min(b[0] for b in bs); x1 = max(b[2] for b in bs)
y0 = min(b[1] for b in bs); y1 = max(b[3] for b in bs)
print("%.9f,%.9f" % ((x0+x1)/2 + 0.0254, (y0+y1)/2))
PY

# One component record's X/Y as the FILE writes them ("5173.2284mil"), read out of
# the extracted Components6/Data.
cat > "$TMP/component_xy.py" <<'PY'
import re, sys, os
data = os.path.join(sys.argv[1], "Components6", "Data")
ref = sys.argv[2].encode()
blob = open(data, "rb").read()
off, found = 0, None
while off < len(blob):
    n = int.from_bytes(blob[off:off+4], "little"); off += 4
    rec = blob[off:off+n]; off += n
    if b"SOURCEDESIGNATOR=" + ref + b"|" in rec:
        found = rec; break
if found is None: sys.exit(1)
x = re.search(rb"\|X=([-0-9.E+]+)mil\|", found)
y = re.search(rb"\|Y=([-0-9.E+]+)mil\|", found)
print(x.group(1).decode(), y.group(1).decode())
PY

# Classes6, in the FILE: exactly ONE record moved, it is the class named, its
# member keys are the only thing that changed, and the class's own UNIQUEID and
# every other key are byte-identical.
cat > "$TMP/class_record.py" <<'PY'
import struct, sys
def recs(p):
    blob = open(p, "rb").read(); off = 0; out = []
    while off < len(blob):
        n = struct.unpack("<I", blob[off:off+4])[0]; off += 4
        out.append(blob[off:off+n]); off += n
    return out
a, b, name = recs(sys.argv[1]), recs(sys.argv[2]), sys.argv[3].encode()
if len(a) != len(b):
    print("the record count moved %d -> %d" % (len(a), len(b))); sys.exit(1)
diff = [i for i in range(len(a)) if a[i] != b[i]]
if len(diff) != 1:
    print("%d record(s) differ, exactly 1 may" % len(diff)); sys.exit(1)
i = diff[0]
keys = lambda r: [x for x in r.rstrip(b"\0").split(b"|") if x]
ka, kb = keys(a[i]), keys(b[i])
if b"NAME=" + name not in kb:
    print("record %d is not class '%s'" % (i, name.decode())); sys.exit(1)
mem = lambda ks: [k for k in ks if k[:1] == b"M" and k[1:2].isdigit()]
ma, mb = mem(ka), mem(kb)
rest = lambda ks, m: [k for k in ks if k not in m]
if rest(ka, ma) != rest(kb, mb):
    print("a non-member key changed: %r vs %r" % (rest(ka, ma), rest(kb, mb))); sys.exit(1)
print("record %d (%s): %d -> %d member key(s), every other key byte-identical; M keys: %s"
      % (i, name.decode(), len(ma), len(mb), b",".join(mb).decode()[:120]))
PY

# Nets6 + Pads6, in the FILE: the table is APPEND-ONLY, its Header states the new
# count, no new record carries another net's width table, and the pads of the
# created net(s) really carry its index.
cat > "$TMP/net_table.py" <<'PY'
import struct, sys
def recs(p):
    blob = open(p, "rb").read(); off = 0; out = []
    while off < len(blob):
        n = struct.unpack("<I", blob[off:off+4])[0]; off += 4
        out.append(blob[off:off+n]); off += n
    return out
def frames(blob, nsubs):
    off, out = 0, []
    while off < len(blob):
        t = blob[off]; off += 1
        subs = []
        for _ in range(nsubs):
            n = struct.unpack("<I", blob[off:off+4])[0]; off += 4
            subs.append(blob[off:off+n]); off += n
        out.append((t, subs))
    return out
name_of = lambda r: next((x[5:].decode() for x in r.rstrip(b"\0").split(b"|")
                          if x.startswith(b"NAME=")), "")
src, out = sys.argv[1], sys.argv[2]
a, b = recs(src + "/Nets6/Data"), recs(out + "/Nets6/Data")
stated = struct.unpack("<I", open(out + "/Nets6/Header", "rb").read()[:4])[0]
if stated != len(b):
    print("Header says %d, the stream holds %d" % (stated, len(b))); sys.exit(1)
if b[:len(a)] != a:
    print("an EXISTING net record moved or changed — the table is not append-only"); sys.exit(1)
new = b[len(a):]
ids = [x for r in a for x in r.split(b"|") if x.startswith(b"UNIQUEID=")]
for r in new:
    if b"MRWIDTH" in r:
        print("a created record carries another net's width table"); sys.exit(1)
    nid = [x for x in r.split(b"|") if x.startswith(b"UNIQUEID=")]
    if not nid or nid[0] in ids:
        print("a created record repeats a UNIQUEID: %r" % nid); sys.exit(1)
names = [name_of(r) for r in new]
print("%d record(s) APPENDED (Header states %d, %d before): %s"
      % (len(new), stated, len(a), ", ".join(names)))
pads = frames(open(out + "/Pads6/Data", "rb").read(), 6)
hit = sorted({name_of(b[struct.unpack("<H", s[4][3:5])[0]])
              for t, s in pads if struct.unpack("<H", s[4][3:5])[0] < len(b)})
found = sorted(set(names) & set(hit))
print("nets the pads now sit on that the file did not have: %s" % ", ".join(found))
if not found:
    print("no pad carries a created net — the assignment did not reach the file"); sys.exit(1)
PY

# comp.pad -> net, on both sides: what the ECO assigned has to come back.
cat > "$TMP/pad_nets.py" <<'PY'
import json, sys
def pads(p):
    ents = json.load(open(p))["result"]["entities"]
    return {"%s.%s" % (e.get("pcb.comp", ""), e.get("pcb.pad", "")): e.get("pcb.net", "")
            for e in ents if e.get("pcb.role") == "pad"}
a, b = pads(sys.argv[1]), pads(sys.argv[2])
diff = {k: (a[k], b.get(k)) for k in a if a[k] != b.get(k)}
if diff:
    print("pad net(s) moved: %r" % list(diff.items())[:4]); sys.exit(1)
print("%d pad(s), same net on both sides" % len(a))
PY


echo "pcbdoc-write-proof — boards: ${BOARDS[*]}  ($REF)"
echo "cli: $CLI"

# ---------------------------------------------------------------------------
# 0. The gesture's pick: a copper track end that sits on neither a pad nor a
#    via (copperAt ranks pads and vias above tracks, so such a point would pick
#    the wrong object), and a target 1 mil to the right — an exact number of the
#    format's units (1/10 000 mil), which is what makes the round trip exact.
# ---------------------------------------------------------------------------
cat > "$TMP/pick.py" <<'PY'
import json, sys
ents = json.load(open(sys.argv[1]))["result"]["entities"]
u = 0.0254 * 1e-4                      # Altium internal unit, mm
# copperAt ranks pad < via < track, so a point inside ANY pad or via picks that
# object instead of the track. Every pad shape counts: a rectangular or oval pad
# is a closed polyline, not a circle, so the test uses the reported BOUNDS.
boxes = [e["bounds"] for e in ents if e.get("pcb.role") in ("pad", "via")]
tracks = []
for e in ents:
    g = e.get("geom", {})
    if e.get("pcb.role") == "track" and g.get("vertices") and len(g["vertices"]) == 2:
        tracks.append((e["id"], g["vertices"], e.get("pcb.net"), e.get("pcb.layer")))
def covered(p):
    return any(b[0] - 0.01 <= p[0] <= b[2] + 0.01 and b[1] - 0.01 <= p[1] <= b[3] + 0.01
               for b in boxes)
for tid, vs, net, layer in tracks:
    if not net or layer not in (1, 32):
        continue
    for k in (0, 1):
        if covered(vs[k]):
            continue
        fx, fy = vs[k]
        tx = (round(fx / u) + 400) * u      # +400 units = 1 mil, exactly
        ty = round(fy / u) * u
        print("%.14f,%.14f %.14f,%.14f %s" % (fx, fy, tx, ty, net))
        sys.exit(0)
sys.exit(1)
PY

GESTURE=0
MOVE_FROM=""; MOVE_TO=""; MOVE_NET=""

for b in "${BOARDS[@]}"; do
    BOARD="$REF/$b.PcbDoc"
    echo
    echo "== $b"
    mkdir -p "$TMP/o-$b" "$TMP/n-$b"
    sha_before="$(sha "$BOARD")"

    # ---- 1a. the original, and its export -------------------------------
    "$CLI" open "$BOARD" --save-as "$TMP/o-$b/$b.vkd" > "$TMP/o-$b.log" 2>&1 \
        || die "$b: the board does not import"
    d_orig="$(digest "$TMP/o-$b/$b.vkd")"
    [[ -n "$d_orig" ]] || die "$b: no digest on the imported board"

    out="$TMP/export-$b.log"
    "$CLI" open "$BOARD" --exec "EXPORTPCBDOC $TMP/$b.PcbDoc" > "$out" 2>&1
    [[ -s "$TMP/$b.PcbDoc" ]] || die "$b: EXPORTPCBDOC wrote nothing ($(tr -d '\n' < "$out" | tail -c 400))"

    read -r n_streams n_same < <(sed -n 's/.*streams       \([0-9]*\) (\([0-9]*\) carry.*/\1 \2/p' "$out")
    if [[ -n "${n_streams:-}" && "$n_streams" == "$n_same" ]]; then
        pass "$b: $n_same/$n_streams streams carry the source's bytes unchanged"
    else
        fail "$b: stream identity not reported as complete (${n_streams:-?}/${n_same:-?})"
    fi
    if grep -q 'records       0 rewritten' "$out"; then
        pass "$b: 0 record rewritten (nothing was edited, nothing may move)"
    else
        fail "$b: an untouched board reported rewritten records"
    fi
    grep -q 'named gaps' "$out" && pass "$b: the named gaps are published (never silent)" \
                                || fail "$b: no named-gap section"

    # ---- 1b. the source is never written ---------------------------------
    [[ "$(sha "$BOARD")" == "$sha_before" ]] && pass "$b: the source file is untouched (sha256 identical)" \
                                             || fail "$b: THE SOURCE FILE CHANGED"

    # ---- 1c. 7-Zip, the independent judge --------------------------------
    if command -v 7z >/dev/null 2>&1; then
        rm -rf "$TMP/xa-$b" "$TMP/xb-$b"
        7z x -y -o"$TMP/xa-$b" "$BOARD" >/dev/null 2>&1
        7z x -y -o"$TMP/xb-$b" "$TMP/$b.PcbDoc" >/dev/null 2>&1
        na="$(find "$TMP/xa-$b" -type f | wc -l)"
        nb="$(find "$TMP/xb-$b" -type f | wc -l)"
        if [[ "$na" -gt 0 && "$na" == "$nb" ]] && diff -r "$TMP/xa-$b" "$TMP/xb-$b" >/dev/null; then
            pass "$b: 7-Zip extracts $na/$nb streams, all byte-identical"
        else
            fail "$b: 7-Zip sees a difference ($na vs $nb streams)"
        fi
    else
        echo "SKIP  7-Zip absent — the independent container judge was not run"
    fi

    # ---- 1d. the round trip, judged by the document digest ---------------
    "$CLI" open "$TMP/$b.PcbDoc" --save-as "$TMP/n-$b/$b.vkd" > "$TMP/back-$b.log" 2>&1 \
        || die "$b: the written board does not import"
    d_back="$(digest "$TMP/n-$b/$b.vkd")"
    [[ "$d_back" == "$d_orig" ]] && pass "$b: re-imported digest == original (${d_orig:0:16}…)" \
                                || fail "$b: digest moved across the round trip ($d_orig → $d_back)"

    # ---- 1e. the Gerbers of the written board ----------------------------
    # The imported board's layers carry no CAM role (a .PcbDoc does not state
    # one), so the kit export path is per LAYER: the same list on both sides,
    # the same file names, byte-for-byte comparison.
    mkdir -p "$TMP/go-$b" "$TMP/gn-$b"
    "$CLI" query "$TMP/o-$b/$b.vkd" --layers 2>/dev/null \
        | grep -o '"name":"[^"]*"' | sed 's/"name":"//;s/"$//' > "$TMP/layers-$b.txt"
    while read -r layer; do
        [[ -z "$layer" ]] && continue
        safe="${layer//\//_}"
        "$CLI" export "$TMP/o-$b/$b.vkd" "$TMP/go-$b/$safe.gbr" --layer "$layer" >/dev/null 2>&1
        "$CLI" export "$TMP/n-$b/$b.vkd" "$TMP/gn-$b/$safe.gbr" --layer "$layer" >/dev/null 2>&1
    done < "$TMP/layers-$b.txt"
    layers="$(find "$TMP/go-$b" -type f 2>/dev/null | wc -l)"
    if [[ "$layers" -gt 0 ]] && diff -r "$TMP/go-$b" "$TMP/gn-$b" >/dev/null; then
        pass "$b: $layers Gerber layer(s) from the rewritten board are byte-identical"
    else
        fail "$b: the Gerber layers changed ($layers file(s) on the original side)"
    fi

    # ---- 1f. the FROM form, on a document loaded from a .vkd -------------
    "$CLI" open "$TMP/o-$b/$b.vkd" --exec "EXPORTPCBDOC $TMP/from-$b.PcbDoc FROM $BOARD" \
        > "$TMP/from-$b.log" 2>&1
    if [[ -s "$TMP/from-$b.PcbDoc" ]] && [[ "$(sha "$TMP/from-$b.PcbDoc")" == "$(sha "$TMP/$b.PcbDoc")" ]]; then
        pass "$b: EXPORTPCBDOC … FROM <board> writes the same file from a .vkd"
    else
        fail "$b: the FROM form did not reproduce the export"
    fi

    # ---- 2. the gesture, on the first board ------------------------------
    if [[ "$b" == "S5M0PCBA1" ]]; then
        "$CLI" query "$TMP/o-$b/$b.vkd" --entities > "$TMP/ents.json" 2>/dev/null
        if read -r MOVE_FROM MOVE_TO MOVE_NET < <(python3 "$TMP/pick.py" "$TMP/ents.json"); then
            GESTURE=1
            "$CLI" open "$BOARD" \
                --exec "PCBTRACKMOVE $MOVE_FROM $MOVE_TO" \
                --exec "EXPORTPCBDOC $TMP/moved.PcbDoc" \
                --save-as "$TMP/moved.vkd" > "$TMP/moved.log" 2>&1
            if grep -q 'end of the track moved' "$TMP/moved.log"; then
                pass "$b: PCBTRACKMOVE $MOVE_FROM → $MOVE_TO on net $MOVE_NET"
            else
                fail "$b: the gesture did not run"
            fi
            d_moved="$(digest "$TMP/moved.vkd")"
            [[ "$d_moved" != "$d_orig" ]] && pass "$b: the edit moved the digest" \
                                          || fail "$b: the gesture changed nothing"
            if [[ -s "$TMP/moved.PcbDoc" ]] \
               && "$CLI" open "$TMP/moved.PcbDoc" --save-as "$TMP/moved-back.vkd" >/dev/null 2>&1; then
                d_back2="$(digest "$TMP/moved-back.vkd")"
                if [[ -n "$d_moved" && -n "$d_back2" && "$d_back2" == "$d_moved" ]]; then
                    pass "$b: the MOVE survives the disk exactly (edited digest == re-imported digest, ${d_moved:0:16}…)"
                else
                    fail "$b: the exported file does not carry the move ($d_moved → $d_back2)"
                fi
            else
                fail "$b: the exported edited board does not import"
            fi
        else
            fail "$b: no free copper track end to move"
        fi
    fi

    # ---- 3. records CREATED (a route) -----------------------------------
    if [[ "$b" == "S5M0PCBA1" ]]; then
        "$CLI" query "$TMP/o-$b/$b.vkd" --entities > "$TMP/ents.json" 2>/dev/null
        if read -r P1 P2 P3 P4 < <(python3 "$TMP/pick_route.py" "$TMP/ents.json"); then
            # The net is the one PCBROUTE should carry: the net of the track whose
            # end is the route's first point.
            RNET="$(python3 - "$TMP/ents.json" "$P1" <<'PY'
import json, sys
ents = json.load(open(sys.argv[1]))["result"]["entities"]
x, y = (float(v) for v in sys.argv[2].split(","))
best = None
for e in ents:
    g = e.get("geom", {})
    if e.get("pcb.role") != "track" or not g.get("vertices") or len(g["vertices"]) != 2:
        continue
    if abs(g["vertices"][0][0]-x) < 1e-6 and abs(g["vertices"][0][1]-y) < 1e-6:
        best = e.get("pcb.net")
    elif abs(g["vertices"][1][0]-x) < 1e-6 and abs(g["vertices"][1][1]-y) < 1e-6:
        best = e.get("pcb.net")
print(best or "")
PY
)"
            if [[ -n "$RNET" ]]; then
                "$CLI" open "$BOARD" \
                    --exec "PCBROUTE NET $RNET LAYER 1 $P1 $P2 $P3 $P4" \
                    --exec "PCBDRC" \
                    --exec "EXPORTPCBDOC $TMP/routed.PcbDoc" \
                    --save-as "$TMP/routed.vkd" > "$TMP/routed.log" 2>&1
                if grep -q 'created       3 record(s) · deleted 0 record(s)' "$TMP/routed.log"; then
                    pass "$b: PCBROUTE NET $RNET LAYER 1 (3 segments) → 3 records CREATED, 0 deleted"
                else
                    fail "$b: the route did not become three records ($(grep -o 'created[^,]*' "$TMP/routed.log" | head -1))"
                fi
                if grep -qE '[1-9][0-9]* violation' "$TMP/routed.log"; then
                    fail "$b: PCBDRC reports a violation on the routed board"
                    grep -oE '[1-9][0-9]* violation(s)?[^"]*' "$TMP/routed.log" | head -3
                else
                    pass "$b: PCBDRC after the route — 0 violation (width and clearance)"
                fi

                "$CLI" open "$TMP/routed.PcbDoc" --save-as "$TMP/routed-back.vkd" \
                    > "$TMP/routed-back.log" 2>&1
                "$CLI" query "$TMP/routed.vkd" --entities > "$TMP/routed-a.json" 2>/dev/null
                "$CLI" query "$TMP/routed-back.vkd" --entities > "$TMP/routed-b.json" 2>/dev/null
                if python3 "$TMP/ents_equal.py" "$TMP/routed-a.json" "$TMP/routed-b.json" \
                        > "$TMP/routed-eq.log" 2>&1; then
                    pass "$b: the routed board re-imports identically — $(cat "$TMP/routed-eq.log")"
                else
                    fail "$b: the routed board does not re-import identically"
                    sed -n '1,4p' "$TMP/routed-eq.log"
                fi
                if command -v 7z >/dev/null 2>&1; then
                    rm -rf "$TMP/xr-$b"
                    7z x -y -o"$TMP/xr-$b" "$TMP/routed.PcbDoc" >/dev/null 2>&1
                    if python3 "$TMP/records_vs_header.py" "$TMP/xr-$b" Tracks6 Vias6 Arcs6 \
                            > "$TMP/hdr.log" 2>&1; then
                        pass "$b: 7-Zip reads the container and every Header states its records ($(cat "$TMP/hdr.log"))"
                    else
                        fail "$b: a storage Header disagrees with the records it holds ($(cat "$TMP/hdr.log"))"
                    fi
                fi
            else
                fail "$b: the picked route point is not on a netted track"
            fi
        else
            fail "$b: no free corridor for a 3-segment route"
        fi

        # ---- 4. records DELETED (a net's copper) ------------------------
        "$CLI" open "$BOARD" \
            --exec "PCBTRACKDEL NET NetD10_1" \
            --exec "EXPORTPCBDOC $TMP/stripped.PcbDoc" \
            --exec "PCBRATSNEST" \
            --save-as "$TMP/stripped.vkd" > "$TMP/stripped.log" 2>&1
        if grep -q 'deleted 2 record(s)' "$TMP/stripped.log"; then
            pass "$b: PCBTRACKDEL NET NetD10_1 → 2 records DELETED, Header follows"
        else
            fail "$b: the deletion did not remove two records ($(grep -o 'deleted [0-9]* record(s)' "$TMP/stripped.log" | head -1))"
        fi
        "$CLI" open "$TMP/stripped.PcbDoc" --exec "PCBRATSNEST" --save-as "$TMP/stripped-back.vkd" \
            > "$TMP/stripped-back.log" 2>&1
        edge_a="$(grep -o 'NET NetD10_1[^"]*' "$TMP/stripped.log" | head -1 | sed 's/  */ /g')"
        edge_b="$(grep -o 'NET NetD10_1[^"]*' "$TMP/stripped-back.log" | head -1 | sed 's/  */ /g')"
        if [[ -n "$edge_a" && "$edge_a" == "$edge_b" ]] && grep -q 'edges=1' <<<"$edge_a"; then
            pass "$b: the net comes back in PCBRATSNEST with the same edge ($edge_a)"
        else
            fail "$b: the ratsnest edge of NetD10_1 differs ('$edge_a' vs '$edge_b')"
        fi
        d_strip_a="$(cdigest "$TMP/stripped.vkd")"
        d_strip_b="$(cdigest "$TMP/stripped-back.vkd")"
        if [[ -n "$d_strip_a" && "$d_strip_a" == "$d_strip_b" ]]; then
            pass "$b: the stripped board re-imports with the SAME content digest (${d_strip_a:0:16}…)"
        else
            fail "$b: the stripped board's content moved across the round trip ($d_strip_a → $d_strip_b)"
        fi

        # ---- 4b. records DELETED and REWRITTEN in one gesture (a gloss) --
        "$CLI" open "$BOARD" \
            --exec "PCBGLOSS WHERE IsTrack" \
            --exec "EXPORTPCBDOC $TMP/glossed.PcbDoc" \
            --save-as "$TMP/glossed.vkd" > "$TMP/glossed.log" 2>&1
        n_del="$(grep -o 'deleted [0-9]* record(s)' "$TMP/glossed.log" | head -1 | grep -o '[0-9]*')"
        n_rew="$(grep -o 'records *[0-9]* rewritten' "$TMP/glossed.log" | head -1 | grep -o '[0-9]*')"
        if [[ -s "$TMP/glossed.PcbDoc" && -n "${n_del:-}" && "$n_del" -gt 0 && -n "${n_rew:-}" && "$n_rew" -gt 0 ]]; then
            pass "$b: PCBGLOSS → $n_rew record(s) rewritten AND $n_del deleted in one export"
        else
            fail "$b: the glossed board did not export (rewritten=${n_rew:-?} deleted=${n_del:-?})"
        fi
        "$CLI" open "$TMP/glossed.PcbDoc" --save-as "$TMP/glossed-back.vkd" > "$TMP/glossed-back.log" 2>&1
        "$CLI" query "$TMP/glossed.vkd" --entities > "$TMP/gloss-a.json" 2>/dev/null
        "$CLI" query "$TMP/glossed-back.vkd" --entities > "$TMP/gloss-b.json" 2>/dev/null
        if python3 "$TMP/ents_equal.py" "$TMP/gloss-a.json" "$TMP/gloss-b.json" > "$TMP/gloss-eq.log" 2>&1; then
            pass "$b: the glossed board re-imports identically — $(cat "$TMP/gloss-eq.log")"
        else
            fail "$b: the glossed board does not re-import identically"
            sed -n '1,4p' "$TMP/gloss-eq.log"
        fi

        # ---- 5. the part's ORIGIN follows a REPOSITION -------------------
        read -r TARGET < <(python3 "$TMP/anchor_plus_mil.py" "$TMP/ents.json" R104)
        "$CLI" open "$BOARD" \
            --exec "SELECTPCB $BOARD REFS R104" \
            --exec "REPOSITION $TARGET" \
            --exec "EXPORTPCBDOC $TMP/part.PcbDoc" \
            --save-as "$TMP/part.vkd" > "$TMP/part.log" 2>&1
        if grep -q 'component origin X/Y and rotation' "$TMP/part.log"; then
            pass "$b: REPOSITION R104 → the Components6 origin is WRITTEN"
        else
            fail "$b: the moved part's origin was not rewritten"
        fi
        if command -v 7z >/dev/null 2>&1; then
            rm -rf "$TMP/xpart-$b"
            7z x -y -o"$TMP/xpart-$b" "$TMP/part.PcbDoc" >/dev/null 2>&1
            read -r X0 Y0 < <(python3 "$TMP/component_xy.py" "$TMP/xa-$b" R104)
            read -r X1 Y1 < <(python3 "$TMP/component_xy.py" "$TMP/xpart-$b" R104)
            if python3 -c 'import sys; a,b,c,d=(float(v) for v in sys.argv[1:5]); \
sys.exit(0 if abs(b-a-1.0) < 5e-5 and abs(d-c) < 5e-5 else 1)' "$X0" "$X1" "$Y0" "$Y1"; then
                pass "$b: the FILE's Components6 X moved by exactly 1.0000 mil ($X0 → $X1), Y untouched ($Y0)"
            else
                fail "$b: the Components6 origin in the file did not move by 1 mil ($X0,$Y0 → $X1,$Y1)"
            fi
        fi
        "$CLI" open "$TMP/part.PcbDoc" --save-as "$TMP/part-back.vkd" > "$TMP/part-back.log" 2>&1
        "$CLI" query "$TMP/part.vkd" --entities > "$TMP/part-a.json" 2>/dev/null
        "$CLI" query "$TMP/part-back.vkd" --entities > "$TMP/part-b.json" 2>/dev/null
        if python3 "$TMP/ents_equal.py" "$TMP/part-a.json" "$TMP/part-b.json" > "$TMP/part-eq.log" 2>&1; then
            pass "$b: the moved part re-imports with its pads and texts in place — $(cat "$TMP/part-eq.log")"
        else
            fail "$b: the moved part does not re-import identically"
            sed -n '1,4p' "$TMP/part-eq.log"
        fi

        # ---- 6. Classes6: the class MEMBERSHIP is written ---------------
        # The gesture is `PCBCLASS ADD "All Nets" GND` — the built-in net class
        # carries NO member in the file, so this is the hardest shape: the M
        # block has to be INSERTED before the '|SELECTED=' anchor Altium itself
        # writes. Judged on the file's own bytes (exactly one record moved, its
        # member keys are the only difference), on the source's streams (106 of
        # 107 unchanged), and on the design sha256 surviving the disk.
        "$CLI" open "$BOARD" \
            --exec 'PCBCLASS ADD "All Nets" GND' \
            --exec "EXPORTPCBDOC $TMP/class.PcbDoc" \
            --save-as "$TMP/class.vkd" > "$TMP/class.log" 2>&1
        d_a="$(sed -n 's/.*design sha256 \([a-f0-9]*\) →.*/\1/p' "$TMP/class.log" | head -1)"
        d_b="$(sed -n 's/.*design sha256 [a-f0-9]* → \([a-f0-9]*\).*/\1/p' "$TMP/class.log" | head -1)"
        if [[ -s "$TMP/class.PcbDoc" ]] && grep -q '1 Classes6 record(s) REWRITTEN' "$TMP/class.log"; then
            pass "$b: PCBCLASS ADD \"All Nets\" GND → 1 Classes6 record REWRITTEN"
        else
            fail "$b: the class edit did not reach the writer"
        fi
        read -r n_streams n_same < <(sed -n 's/.*streams       \([0-9]*\) (\([0-9]*\) carry.*/\1 \2/p' "$TMP/class.log")
        if [[ -n "${n_streams:-}" && "$n_same" -eq $((n_streams - 1)) ]]; then
            pass "$b: $n_same/$n_streams streams unchanged — only Classes6 moved"
        else
            fail "$b: the class export touched more than one stream (${n_same:-?}/${n_streams:-?})"
        fi
        if command -v 7z >/dev/null 2>&1; then
            rm -rf "$TMP/xcl-$b"
            7z x -y -o"$TMP/xcl-$b" "$TMP/class.PcbDoc" >/dev/null 2>&1
            if python3 "$TMP/class_record.py" "$TMP/xa-$b/Classes6/Data" \
                    "$TMP/xcl-$b/Classes6/Data" "All Nets" > "$TMP/class-bytes.log" 2>&1; then
                pass "$b: the FILE's Classes6 — $(cat "$TMP/class-bytes.log")"
            else
                fail "$b: the Classes6 bytes are not what the model says ($(cat "$TMP/class-bytes.log"))"
            fi
        fi
        "$CLI" open "$TMP/class.PcbDoc" --exec "PCBCLASS LIST" --save-as "$TMP/class-back.vkd" \
            > "$TMP/class-back.log" 2>&1
        d_back="$(sed -n 's/.*class(es) · design sha256 \([a-f0-9]*\).*/\1/p' "$TMP/class-back.log" | head -1)"
        if [[ -n "$d_b" && "$d_back" == "$d_b" ]]; then
            pass "$b: the class membership survives the disk — design sha256 $d_b on both sides ($d_a before)"
        else
            fail "$b: the class model moved across the round trip ($d_b vs ${d_back:-?})"
        fi

        # ---- 7. Nets6 and the pad's net index ---------------------------
        # `ECO APPLY net.add:…` puts nets on pads the FILE never heard of (the
        # sheet has 36 nets, the board 32). Before this card the export of that
        # gesture reported 107/107 streams unchanged and handed the ORIGINAL FILE
        # back: the assignment was lost in silence. Now the net record is
        # APPENDED to Nets6 and the pad's index follows the document — judged on
        # the file's bytes (append-only, Header follows, no foreign width table)
        # and on the re-import (same pads on the same nets, same content digest).
        if [[ -f "$SCH/$b.SchDoc" ]]; then
            "$CLI" open "$BOARD" \
                --exec "ECODIFF $SCH/$b.SchDoc" \
                --exec "ECO APPLY net.add:STOF_AvC net.add:+3V3_esp" \
                --exec "EXPORTPCBDOC $TMP/nets.PcbDoc" \
                --save-as "$TMP/nets.vkd" > "$TMP/nets.log" 2>&1
            if grep -q '2 applied' "$TMP/nets.log" \
               && grep -q '2 net record(s) CREATED in Nets6' "$TMP/nets.log"; then
                pass "$b: ECO net.add ×2 → 2 Nets6 records CREATED (the table follows the document)"
            else
                fail "$b: the ECO net.add gesture did not reach Nets6 ($(grep -o 'ECO APPLY: [^"]*' "$TMP/nets.log" | head -1))"
            fi
            if command -v 7z >/dev/null 2>&1; then
                rm -rf "$TMP/xnt-$b"
                7z x -y -o"$TMP/xnt-$b" "$TMP/nets.PcbDoc" >/dev/null 2>&1
                if python3 "$TMP/net_table.py" "$TMP/xa-$b" "$TMP/xnt-$b" > "$TMP/nets-bytes.log" 2>&1; then
                    pass "$b: the FILE's Nets6 — $(tr '\n' '; ' < "$TMP/nets-bytes.log" | sed 's/; $//')"
                else
                    fail "$b: the Nets6 bytes are not what the model says ($(cat "$TMP/nets-bytes.log"))"
                fi
            fi
            "$CLI" open "$TMP/nets.PcbDoc" --save-as "$TMP/nets-back.vkd" > "$TMP/nets-back.log" 2>&1
            "$CLI" query "$TMP/nets.vkd" --entities > "$TMP/nets-a.json" 2>/dev/null
            "$CLI" query "$TMP/nets-back.vkd" --entities > "$TMP/nets-b.json" 2>/dev/null
            if python3 "$TMP/pad_nets.py" "$TMP/nets-a.json" "$TMP/nets-b.json" > "$TMP/nets-eq.log" 2>&1; then
                pass "$b: the assigned nets come back from the file — $(cat "$TMP/nets-eq.log")"
            else
                fail "$b: the pad nets do not survive the round trip ($(cat "$TMP/nets-eq.log"))"
            fi
            d_na="$(cdigest "$TMP/nets.vkd")"
            d_nb="$(cdigest "$TMP/nets-back.vkd")"
            if [[ -n "$d_na" && "$d_na" == "$d_nb" ]]; then
                pass "$b: the board with the created nets re-imports with the SAME content digest (${d_na:0:16}…)"
            else
                fail "$b: the created nets moved the content digest ($d_na → $d_nb)"
            fi
        else
            echo "SKIP  $b: no $SCH/$b.SchDoc — the ECO net.add stage was not run"
        fi
    fi
done

# ---------------------------------------------------------------------------
# 3. Refusals, named and file-free.
# ---------------------------------------------------------------------------
echo
echo "== refusals"
OLD="$TMP/old.PcbDoc"
cp "$REF/S5M0PCBA1.PcbDoc" "$OLD"
# Same byte length on purpose: the frame check reads the header text, and a
# rewritten header of another length would be a different bug (the container's
# stream size).
perl -0pi -e 's/PCB 6\.0 Binary File/PCB 5.1 Binary File/' "$OLD"
out="$TMP/refuse-version.log"
"$CLI" open "$OLD" --exec "EXPORTPCBDOC $TMP/old-out.PcbDoc" > "$out" 2>&1
if grep -q 'REFUSED' "$out" && grep -q 'PCB 5.1' "$out" && [[ ! -e "$TMP/old-out.PcbDoc" ]]; then
    pass "another version is refused by name and writes nothing"
else
    fail "the version refusal did not fire (or wrote a file anyway)"
fi

old_sha="$(sha "$OLD")"
out="$TMP/refuse-overwrite.log"
"$CLI" open "$OLD" --exec "EXPORTPCBDOC $OLD" > "$out" 2>&1
if grep -q 'never writes over' "$out" && [[ "$(sha "$OLD")" == "$old_sha" ]]; then
    pass "an export onto its own source is refused"
else
    fail "the write-over guard did not fire"
fi

# ---------------------------------------------------------------------------
# 4. gerber-ref-diff, replayed: the visual reference must stay green.
# ---------------------------------------------------------------------------
echo
if [[ -n "${VIKICAD_SKIP_REFDIFF:-}" ]]; then
    echo "SKIP  gerber-ref-diff (VIKICAD_SKIP_REFDIFF is set)"
elif [[ ! -x "$ROOT/build/debug/gui/vikicad" ]]; then
    echo "SKIP  gerber-ref-diff — no debug GUI binary"
else
    refdiff="$TMP/refdiff.log"
    if [[ -n "${DISPLAY:-}" ]]; then
        bash "$ROOT/scripts/gerber-ref-diff.sh" > "$refdiff" 2>&1
    else
        xvfb-run -a env QT_QPA_PLATFORM=xcb bash "$ROOT/scripts/gerber-ref-diff.sh" > "$refdiff" 2>&1
    fi
    rc=$?
    npass="$(grep -c '^PASS ' "$refdiff")"
    nfail="$(grep -c '^FAIL ' "$refdiff")"
    if [[ "$rc" -eq 0 && "$nfail" -eq 0 ]]; then
        pass "gerber-ref-diff: $npass layer(s) PASS, 0 FAIL"
    elif grep -q 'SKIP: gerbv' "$refdiff"; then
        echo "SKIP  gerber-ref-diff — $(grep 'SKIP: gerbv' "$refdiff")"
    else
        fail "gerber-ref-diff: $npass PASS / $nfail FAIL (see $refdiff)"
        cp "$refdiff" "$TMP/refdiff-failed.log" 2>/dev/null
        grep '^FAIL ' "$refdiff" | head -8
    fi
fi

echo
if [[ "$FAILS" -eq 0 ]]; then
    echo "pcbdoc-write-proof: ALL GREEN (gesture: $GESTURE)"
    exit 0
fi
echo "pcbdoc-write-proof: $FAILS FAILURE(S)"
exit 1
