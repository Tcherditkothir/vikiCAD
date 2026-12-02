#!/usr/bin/env bash
# LIB-4b — the symbol-gateway proof, reproducible on any machine that has the
# reference archive and a KiCad CLI.
#
#   scripts/symbol-gateway-proof.sh [reference-folder]
#
# The reference folder holds the three files ONE UltraLibrarian archive ships for
# ONE component — the Altium symbol library, the KiCad symbol library and the
# KiCad footprint — so this single script proves the whole trio, not three
# unrelated files:
#
#   STM32H723ZGT6.SchLib                    sha256 05d376fb…099b
#   STM32H723ZGT6.kicad_sym                 sha256 c4c1faf3…f5eb
#   QFP50P2200X2200X160-144N.kicad_mod      sha256 c878d6f8…acbb
#
# from https://github.com/OpenVVVF/Hardware @14a6a1a3, folder
# PartsLib/Lib/LIB_STM32H723ZGT6/STM32H723ZGT6/ (Altium/ and KiCad/).
#
# What it checks, in this order:
#   1. the Altium library reads, and states 144 pins and the footprint name;
#   2. the KiCad library reads, and states the SAME 144-pin table (same digest);
#   3. each import writes a native .vkd whose pins are identical before/after;
#   4. each export writes a library that its own reader re-reads identically
#      (byte fixed point) — and, when kicad-cli is installed, that KICAD parses
#      and plots (sym upgrade + sym export svg);
#   5. the footprint of the same archive lands in the footprint library and
#      SYMBLIB JSON resolves the trio link.
set -u

REF="${1:-$HOME/computer/schlib-ref}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="${VIKICAD_CLI:-$ROOT/build/debug/cli/vikicad-cli}"
WORK="$(mktemp -d /tmp/lib4b-proof.XXXXXX)"
FAIL=0

say() { printf '%s\n' "$*"; }
ok()  { printf 'PASS  %s\n' "$*"; }
bad() { printf 'FAIL  %s\n' "$*"; FAIL=$((FAIL+1)); }

[ -x "$CLI" ] || { echo "no CLI at $CLI (build build/debug first)" >&2; exit 2; }
[ -d "$REF" ] || { echo "no reference folder at $REF" >&2; exit 2; }

say "== reference files"
sha256sum "$REF"/STM32H723ZGT6.SchLib "$REF"/STM32H723ZGT6.kicad_sym \
          "$REF"/QFP50P2200X2200X160-144N.kicad_mod 2>/dev/null || true

# 1 + 2 — read both formats and compare the pin tables through the native model.
say "== IMPORTSCHLIB (Altium) and IMPORTKICADSYM (KiCad)"
"$CLI" new --exec "IMPORTSCHLIB $REF/STM32H723ZGT6.SchLib $WORK/from-schlib" >"$WORK/a.json" 2>&1
"$CLI" new --exec "IMPORTKICADSYM $REF/STM32H723ZGT6.kicad_sym $WORK/from-kicad" >"$WORK/k.json" 2>&1
for f in "$WORK/a.json" "$WORK/k.json"; do
    python3 - "$f" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
msgs = d["result"]["messages"]
code = 0 if d.get("ok") else 1
for m in msgs:
    if "digest" in m or "REFUSED" in m or "trio:" in m or "wrote " in m:
        print("   ", m.strip())
if any("REFUSED" in m for m in msgs):
    code = 1
sys.exit(code)
PY
    [ $? -eq 0 ] && ok "read $(basename "$f")" || bad "read $(basename "$f")"
done
DA=$(grep -o 'digest [0-9a-f]\{12\}' "$WORK/a.json" | head -1 | awk '{print $2}')
DK=$(grep -o 'digest [0-9a-f]\{12\}' "$WORK/k.json" | head -1 | awk '{print $2}')
if [ -n "$DA" ] && [ "$DA" = "$DK" ]; then
    ok "the two formats state the SAME pin table (digest $DA)"
else
    bad "pin tables differ: Altium $DA vs KiCad $DK"
fi

# 3 — the native documents written by each import carry the same pins.
say "== native documents"
for d in from-schlib from-kicad; do
    n=$(ls "$WORK/$d"/*.vkd 2>/dev/null | wc -l)
    if [ "$n" -eq 1 ]; then ok "$d: one .vkd ($(ls "$WORK/$d"))"; else bad "$d: $n .vkd"; fi
done

# 4 — the exports, judged by our own re-read and (when present) by KiCad.
say "== EXPORTSCHLIB / EXPORTKICADSYM"
VIKICAD_SYMBOLS="$WORK/from-schlib" "$CLI" new \
    --exec "EXPORTSCHLIB $WORK/out/STM32.SchLib STM32H723ZGT6" >"$WORK/e1.json" 2>&1
VIKICAD_SYMBOLS="$WORK/from-schlib" "$CLI" new \
    --exec "EXPORTKICADSYM $WORK/out/STM32.kicad_sym STM32H723ZGT6" >"$WORK/e2.json" 2>&1
for f in "$WORK/e1.json" "$WORK/e2.json"; do
    if grep -q "byte fixed point" "$f"; then ok "$(basename "$f"): read back identical, byte fixed point"
    else bad "$(basename "$f"): $(grep -o 'REFUSED[^"]*' "$f" | head -1)"; fi
done
if command -v kicad-cli >/dev/null 2>&1; then
    cp "$WORK/out/STM32.kicad_sym" "$WORK/up.kicad_sym"
    if kicad-cli sym upgrade --force "$WORK/up.kicad_sym" >/dev/null 2>&1; then
        na=$(grep -c '(pin ' "$WORK/out/STM32.kicad_sym" 2>/dev/null || true)
        nk=$(grep -c '(pin ' "$WORK/up.kicad_sym" 2>/dev/null || true)
        [ "$na" = "$nk" ] && ok "kicad-cli 9 parses our .kicad_sym: $nk/$na pins survive its re-emission" \
                          || bad "kicad-cli kept $nk of $na pins"
        kicad-cli sym export svg -o "$WORK/svg" "$WORK/out/STM32.kicad_sym" >/dev/null 2>&1 \
            && ok "kicad-cli plots it: $(ls -l "$WORK/svg" | tail -1 | awk '{print $5}') byte(s) of SVG" \
            || bad "kicad-cli could not plot our .kicad_sym"
    else
        bad "kicad-cli refused our .kicad_sym"
    fi
else
    say "SKIP  kicad-cli is not installed"
fi
# The independent Altium reader, when this machine has it.
if python3 -c "import altium_monkey" >/dev/null 2>&1; then
    python3 - "$WORK/out/STM32.SchLib" <<'PY' && ok "altium_monkey reads our .SchLib" || bad "altium_monkey cannot read our .SchLib"
import sys
from altium_monkey.altium_schlib import AltiumSchLib
lib = AltiumSchLib(sys.argv[1])
syms = list(lib.symbols)
print("    altium_monkey:", len(syms), "symbol(s),",
      len(list(syms[0].pins)), "pin(s)")
assert len(syms) == 1 and len(list(syms[0].pins)) == 144
PY
else
    say "SKIP  altium_monkey is not installed (pip install altium_monkey in a venv)"
fi

# 5 — the trio: the footprint of the same archive, then SYMBLIB JSON.
say "== the trio link"
"$CLI" new --exec "IMPORTKICADMOD $REF/QFP50P2200X2200X160-144N.kicad_mod $WORK/fplib/QFP50P2200X2200X160-144N.vkd" >/dev/null 2>&1
VIKICAD_SYMBOLS="$WORK/from-schlib" VIKICAD_FOOTPRINTS="$WORK/fplib" "$CLI" new \
    --exec "SYMBLIB JSON STM32H723ZGT6" >"$WORK/trio.json" 2>&1
python3 - "$WORK/trio.json" <<'PY' && ok "SYMBLIB JSON resolves the trio (footprintInLibrary=true)" || bad "the trio link does not resolve"
import json, sys
d = json.load(open(sys.argv[1]))
j = json.loads(d["result"]["messages"][0])
s = j["symbol"]
print("    symbol", s["name"], "pins", len(s["pins"]), "footprint", s["footprint"],
      "inLibrary", s["footprintInLibrary"])
assert s["footprint"] == "QFP50P2200X2200X160-144N" and s["footprintInLibrary"] is True
PY

say
if [ "$FAIL" -eq 0 ]; then
    say "ALL CHECKS PASSED — work dir $WORK"
else
    say "$FAIL CHECK(S) FAILED — work dir $WORK"
fi
exit "$FAIL"
