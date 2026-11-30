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
#   3. REFUS NOM MÉ. A board claiming another version ("PCB 5.1 Binary File")
#      is refused by name and writes no file; an export onto its own source is
#      refused.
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
sha() { sha256sum "$1" | cut -d' ' -f1; }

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
