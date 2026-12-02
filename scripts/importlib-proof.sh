#!/usr/bin/env bash
# LIB-7 — the IMPORTLIB proof: REAL component packages, in, end to end.
#
#   scripts/importlib-proof.sh [reference-folder] [work-folder]
#
# The reference folder holds the packages the card names. Every file in it is a
# VENDOR file, downloaded (see docs/DEVLOG.md for the exact URL and the sha256 of
# each one); none is written by this repository:
#
#   stm32/      UltraLibrarian, ONE component in BOTH footprint formats
#               (Altium .PcbLib + KiCad .kicad_mod), plus .SchLib/.kicad_sym,
#               a STEP and a PDF. The two formats agree.
#   div/        UltraLibrarian, the same shape, and its two formats DISAGREE on
#               pad size (a real vendor divergence, not a fault of this build).
#   sm02b/      SnapEDA, KiCad ONLY (.kicad_mod + STEP): the "no .PcbLib" case.
#   samacsys/   real SamacSys .zip archives: one with a KiCad footprint and no
#               Altium library, one with NO footprint source at all.
#
# What it checks, in order, and the numbers it quotes:
#   1. the inventory names the formats, the STEP and the PDF before importing;
#   2. the choice follows the written priority and the two formats are COMPARED
#      by designator (agreement and disagreement both proven);
#   3. the native entry is written, re-read, and BOTH library readers resolve it
#      from the outside (FOOTLIB / SYMBLIB on the written folder);
#   4. an entry the package cannot complete is NAMED incomplete;
#   5. a package with no footprint source is REFUSED by name and writes nothing;
#   6. FOOTCHECK runs on what was imported and its verdict is reported.
set -u

REF="${1:-$HOME/computer/importlib-ref}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="${VIKICAD_CLI:-$ROOT/build/debug/cli/vikicad-cli}"
WORK="${2:-$(mktemp -d /tmp/lib7-proof.XXXXXX)}"
FAIL=0

say() { printf '%s\n' "$*"; }
ok()  { printf 'PASS  %s\n' "$*"; }
bad() { printf 'FAIL  %s\n' "$*"; FAIL=$((FAIL+1)); }

[ -x "$CLI" ] || { echo "no CLI at $CLI (build build/debug first)" >&2; exit 2; }
[ -d "$REF" ] || { echo "no reference folder at $REF" >&2; exit 2; }
mkdir -p "$WORK"

# The messages of the last command, one per line.
msgs() {
    python3 - "$1" <<'PY'
import json, sys
try:
    with open(sys.argv[1], encoding="utf-8", errors="replace") as f:
        doc = json.load(f)
except Exception as exc:  # noqa: BLE001
    print("BAD JSON: %s" % exc)
    sys.exit(1)
for line in doc.get("result", {}).get("messages", []):
    print(line)
PY
}

# One IMPORTLIB run. $1 = package, $2 = destination ("" = inventory only),
# $3 = extra tokens.
run_import() {
    local pkg="$1" dest="$2" extra="${3:-}"
    if [ -n "$dest" ]; then
        "$CLI" new --exec "IMPORTLIB $pkg $dest $extra" > "$WORK/last.json" 2>&1
    else
        "$CLI" new --exec "IMPORTLIB $pkg $extra" > "$WORK/last.json" 2>&1
    fi
    msgs "$WORK/last.json" > "$WORK/last.txt"
}

expect() { # expect <label> <pattern>
    if grep -qF -- "$2" "$WORK/last.txt"; then ok "$1"; else bad "$1 (missing: $2)"; fi
}
refuse() { # refuse <label> <pattern>
    if grep -qF -- "$2" "$WORK/last.txt"; then bad "$1 (present: $2)"; else ok "$1"; fi
}

say "== reference packages"
for p in stm32 div sm02b b2b; do
    [ -d "$REF/$p" ] && say "  $p/  (folder package)" || bad "missing package $REF/$p"
done
ls "$REF"/samacsys/*.zip >/dev/null 2>&1 && say "  samacsys/  ($(ls "$REF"/samacsys/*.zip | wc -l) vendor .zip archive(s))" \
    || bad "missing $REF/samacsys/*.zip"

# ---------------------------------------------------------------- 1. INVENTORY
say ""
say "== 1. inventory — the package says what it holds before anything is imported"
run_import "$REF/stm32" ""
expect "the archive is recognised and counted" "folder, 6 file(s)"
expect "the Altium footprint library is named" "pcblib 1 (Altium footprint library (.PcbLib))"
expect "the KiCad footprint is named" "kicad_mod 1 (KiCad footprint (.kicad_mod))"
expect "the symbol libraries are named" "schlib 1 (Altium symbol library (.SchLib))"
expect "the STEP is named with its size" "step: '3D/STM32H723ZGT6.stp' (6830674 byte(s))"
expect "the PDF is named" "pdf: 'How_To_Use_Models.pdf'"
expect "the priority is written out" "Altium .PcbLib/.IntLib first"
refuse "an inventory-only run writes nothing" "wrote "

# ------------------------------------------------------- 2. CHOICE + COMPARISON
say ""
say "== 2. choice and comparison — Altium first, and both formats are read"
run_import "$REF/stm32" ""
expect "Altium is the source chosen" "source chosen: Altium footprint library (.PcbLib)"
expect "the Altium footprint carries 144 pads" "144 pad(s)"
expect "the KiCad twin is read too" "both formats are read and compared"
expect "144 designators are shared" "144 designator(s) shared"
expect "the two formats agree" "tolerance 0.010 mm) — agree"
expect "the symbol is read with its 144 pins" "symbol 'STM32H723ZGT6': 144 pin(s)"

run_import "$REF/div" ""
expect "a real divergence is a DISAGREEMENT" "DISAGREE"
expect "the diverging pad is named with both sizes" "worst pad '"

# ---------------------------------------------------------------- 3. THE ENTRY
say ""
say "== 3. the entry — written, re-read, and resolved from the outside"
run_import "$REF/stm32" "$WORK/stm32"
expect "the footprint document is written" "144 pad(s), 3D reference '../3d/"
expect "the symbol document is written with its pin digest" "144 pin(s), digest"
expect "the entry is complete" "complete"
expect "the trio resolves through both library readers" "trio: footprint 'QFP50P2200X2200X160-144N' <-> symbol 'STM32H723ZGT6'"
expect "FOOTCHECK ran" "FOOTCHECK on what was imported"

if [ -f "$WORK/stm32/index.json" ]; then ok "the trio index exists on disk"
else bad "no index.json under $WORK/stm32"; fi
VIKICAD_FOOTPRINTS="$WORK/stm32" "$CLI" new --exec "FOOTLIB JSON QFP50P2200X2200X160-144N" > "$WORK/footlib.json" 2>&1
if grep -q 'STM32H723ZGT6' "$WORK/footlib.json"; then
    ok "FOOTLIB resolves the trio link of the imported footprint"
else
    bad "FOOTLIB does not state the symbol link (see $WORK/footlib.json)"
fi
VIKICAD_SYMBOLS="$WORK/stm32" "$CLI" new --exec "SYMBLIB JSON STM32H723ZGT6" > "$WORK/symblib.json" 2>&1
if grep -q 'QFP50P2200X2200X160-144N' "$WORK/symblib.json"; then
    ok "SYMBLIB resolves the footprint link of the imported symbol"
else
    bad "SYMBLIB does not state the footprint link (see $WORK/symblib.json)"
fi

# ------------------------------------------------- 4. THE INCOMPLETE IS NAMED
say ""
say "== 4. an entry the package cannot complete is NAMED incomplete"
run_import "$REF/sm02b" "$WORK/sm02b"
expect "the KiCad-only package falls back to KiCad" "source chosen: KiCad footprint (.kicad_mod)"
expect "the stated 3D reference is bound to the shipped STEP" "the reference the source states"
expect "the entry is NAMED incomplete" "INCOMPLETE"
expect "the missing symbol is named" "symbol NO"
expect "the datasheet absence is named" "no datasheet in the package"

# --------------------------------------------- 5. A REAL ZIP, AND A REFUSAL
say ""
say "== 5. real vendor ZIP archives"
ZIP_KICAD="$REF/samacsys/LIB_BH1680FVC-TR.zip"
ZIP_NONE="$REF/samacsys/LIB_TCA9534APWR.zip"
if [ -f "$ZIP_KICAD" ]; then
    run_import "$ZIP_KICAD" "$WORK/bh1680" "CLEARANCE 0.15"
    expect "the ZIP is opened and unpacked" "ZIP archive, 63 file(s)"
    expect "its KiCad footprint is the source" "source chosen: KiCad footprint (.kicad_mod)"
    expect "a native document was written" "imported into"
    expect "the missing Altium library is named" "no Altium footprint library"
else
    bad "missing $ZIP_KICAD"
fi
if [ -f "$ZIP_NONE" ]; then
    run_import "$ZIP_NONE" "$WORK/none"
    expect "a package with no footprint source is REFUSED by name" "REFUSED — the package carries no footprint source"
    expect "the refusal names the formats it does hold" "the package holds:"
    if [ -f "$WORK/none/index.json" ]; then bad "the refused package wrote an index anyway"
    else ok "the refused package wrote nothing"; fi
else
    bad "missing $ZIP_NONE"
fi

# --------------------------------------------------------------- 6. FOOTCHECK
say ""
say "== 6. FOOTCHECK on what was imported — a failure is REPORTED, never repaired"
run_import "$REF/stm32" "$WORK/stm32b" "CLEARANCE 0.15"
expect "a footprint control ran on the imported footprint" "FOOTCHECK QFP50P2200X2200X160-144N"
expect "the clearance threshold is the one stated on the line" "CLEARANCE 0.1500 mm from the command line"
expect "the verdict is reported with counters" "check(s):"

# ------------------------------------------ 7. A BARE HOLE IS NOT A BAD RING
say ""
say "== 7. non-plated holes (LIB-9) — a bare hole has no annular ring to judge"
# The two real packages whose mounting holes are NOT plated. Before LIB-9 the
# control refused them for having no ring around a hole wider than its copper —
# a good footprint refused by a control that could not read the fact.
run_import "$REF/div" "$WORK/div" "CLEARANCE 0.15"
expect "the two bare mounting holes are named, not refused" \
    "hole      n/a  2 non-plated hole(s) '11', '12': no annular ring is expected"
refuse "no through-hole pad is judged against a ring it does not have" "hole      FAIL"

run_import "$REF/b2b" "$WORK/b2b" "CLEARANCE 0.15"
expect "the bare hole of the B2B package is named" \
    "1 non-plated hole(s) 'MH1': no annular ring is expected"
expect "the two PLATED through-holes of the same package are still judged" \
    "2 through-hole pad(s): every hole fits inside its pad"
refuse "and no hole is refused as a ring" "hole      FAIL"

# THE ROUND TRIP: native -> Altium -> native. If the writer dropped `pcb.plated`,
# the re-imported footprint would state a PLATED pad whose copper is missing and
# the hole check would refuse it; it must not.
VIKICAD_FOOTPRINTS="$WORK/b2b" "$CLI" new --exec "EXPORTPCBLIB $WORK/b2b-out B2BXHAMLFSN" \
    > "$WORK/last.json" 2>&1
msgs "$WORK/last.json" > "$WORK/last.txt"
expect "the export states the bare hole in the file it writes" "written NON-PLATED"
mkdir -p "$WORK/b2b-rt"
cp "$WORK"/b2b-out/*.PcbLib "$WORK/b2b-rt/"
run_import "$WORK/b2b-rt" "$WORK/b2b-rt-lib" "CLEARANCE 0.15"
expect "the re-imported footprint still names its bare hole" \
    "1 non-plated hole(s) 'MH1': no annular ring is expected"
refuse "the round trip does not turn the bare hole into a ring" "hole      FAIL"
expect "and the re-imported footprint passes the control" "ACCEPTED"

# ------------------------------- 8. THE COURTYARD IS READ, NOT ASSUMED (LIB-10)
say ""
say "== 8. the courtyard's layer — read where the vendor drew it, and NAMED"
# The Altium format has NO courtyard field: the rectangle is drawn on a
# mechanical layer, and the layer is the vendor's choice. Measured on these real
# packages: UltraLibrarian draws the BODY on Mechanical 15 and the COURTYARD on
# Mechanical 16 (its 15 is exactly the KiCad twin's F.Fab, its 16 exactly
# F.CrtYd), while Altium's OWN LDL1117S50R_ draws the courtyard on 15. A reader
# that assumes 15 reads a body and refuses a part the vendor drew validly.
run_import "$REF/stm32" "$WORK/court-stm32" "CLEARANCE 0.15"
expect "the QFP courtyard is read on Mechanical 16" \
    "courtyard pass Mechanical 16, x[-11.725,11.725] y[-11.725,11.725]"
expect "and the layer it did NOT use is named" \
    "read on Mechanical 16 (Mechanical 15 does not contain the pads)"
refuse "no QFP pad is reported outside the courtyard any more" "outside the courtyard"

run_import "$REF/div" "$WORK/court-div" "CLEARANCE 0.15"
expect "the 524265E courtyard is read on Mechanical 16" \
    "courtyard pass Mechanical 16, x[-22.550,22.550] y[-4.800,4.800]"
refuse "no 524265E pad is reported outside the courtyard any more" "outside the courtyard"

run_import "$REF/b2b" "$WORK/court-b2b" "CLEARANCE 0.15"
expect "the B2B package keeps its courtyard on Mechanical 15" \
    "courtyard pass Mechanical 15, x[-4.950,2.450] y[-2.350,3.400] (7.400 x 5.750 mm)"
refuse "a courtyard that contains the pads is not swapped for 16" "read on Mechanical 16"

# THE LAYER SURVIVES A ROUND TRIP through our own Altium writer: a courtyard is
# geometry, so it is written as the tracks it is — on the layer it was drawn on —
# and re-reading applies the same rule to the same drawing.
VIKICAD_FOOTPRINTS="$WORK/court-stm32" "$CLI" new \
    --exec "EXPORTPCBLIB $WORK/court-rt-out QFP50P2200X2200X160-144N" > "$WORK/last.json" 2>&1
mkdir -p "$WORK/court-rt"
cp "$WORK"/court-rt-out/*.PcbLib "$WORK/court-rt/"
run_import "$WORK/court-rt" "$WORK/court-rt-lib" "CLEARANCE 0.15"
expect "the written .PcbLib keeps the courtyard on Mechanical 16" \
    "courtyard pass Mechanical 16, x[-11.725,11.725]"

# THE OTHER CONVENTION, on a real Altium library: 15 IS the courtyard there, so
# no fallback may fire. Absent on a machine without the vault mount.
INTLIB="${VIKICAD_INTLIB:-/mnt/ssd120/LSB/_3_Ressources/25-PCB_Desing/Library_and_schematic/ALTIUM/Composantes_Telecharges/LDL1117S50R_.IntLib}"
if [ -f "$INTLIB" ]; then
    "$CLI" new --exec "IMPORTPCBLIB $INTLIB $WORK/court-intlib" > "$WORK/last.json" 2>&1
    msgs "$WORK/last.json" > "$WORK/last.txt"
    expect "the real Altium IntLib is written" "1 footprint(s) written"
    VIKICAD_FOOTPRINTS="$WORK/court-intlib" "$CLI" new \
        --exec "FOOTCHECK SOT230P700X180-4N CLEARANCE 0.15" > "$WORK/last.json" 2>&1
    msgs "$WORK/last.json" > "$WORK/last.txt"
    expect "its courtyard stays on Mechanical 15 (Altium's own convention)" \
        "courtyard pass Mechanical 15, x[-4.255,4.255] y[-3.500,3.500]"
    expect "and the footprint is ACCEPTED" "ACCEPTED"
else
    say "  (skipped: LDL1117S50R_.IntLib is not on this machine)"
fi

say ""
say "== summary"
if [ "$FAIL" -eq 0 ]; then
    say "importlib-proof: ALL CHECKS PASSED — work folder $WORK"
    exit 0
fi
say "importlib-proof: $FAIL FAILURE(S) — work folder $WORK"
exit 1
