# Changelog

## Unreleased

- **The drill reaches the model — `pcb.drill`, and PCB3D's copper stops being an upper bound (LIB-12, card
  `t_f3ee8c9f`).** LIB-11 extruded the board's copper and measured that the `.vkd` carried **no hole**: the
  drill lives in Pads6 sub-record 5 and Vias6 and the reader walked past it, so pads and vias were
  extruded **solid**. Both offsets are now read and **measured, not supposed** — pad hole at Pads6
  sub-record 5 **+45**, via hole at Vias6 **+25** — cross-read against KiCad 9's `altium_parser_pcb.cpp`
  (APAD6/AVIA6) and against each kit's own NC-drill report, whose per-tool table lands **tool for tool**
  on the histogram read at those offsets: S5M0PCBA1 **182** holes (69 drilled pads + 113 vias) = `.DRR`
  "Totals 182", S5M0PCBB1 **330** = "Totals 330". The diameter goes on the entity as `pcb.drill` (mm);
  an SMD pad states none and carries no key. The **writer follows**: the same bytes are patched back, an
  untouched board rewrites **no** record and returns identical streams, a via the editor creates is a
  clone whose donor's hole is **overwritten with the drill it receives**, and a drill the document would
  lose is **named**, never dropped in silence. In the 3D board the hole is cut **twice** — the barrel
  loses the cylinder over its whole z-span and **each layer's film loses the disc** (cutting the barrel
  alone left the films exactly where they were, measured). On S5M0PCBA1 the copper drops from LIB-11's
  125.0841 / 123.9347 mm³ to **122.1324 / 120.8968 mm³** (areas 3434.544 / 3399.797 mm²) and the solids
  from 341.4970 to **294.0966 mm³** = −**47.4003 mm³**, exactly Σ(π r² × the 0.4826 mm span); the union
  loses **83.0067 / 85.4325 mm²** rather than the 98.2187 mm² of discs, because the rest of each disc
  lands where another object already closes the copper — the fusion decides, and the gap is cited, not
  smoothed. **Two pads** (the 2.4 mm NPTH of `to_BB1`, drawn 2.4 mm round) state a hole as wide as their
  copper: nothing is left of them, so no solid is added (**739** instead of 741), they are counted and
  named, and their layer still counts them — the Gerber flashes them too, so the independent 297 / 200
  check holds. S5M0PCBB1 follows: 330 holes, 193.8000 mm³ of barrels, films **154.3769 / 148.8471 mm³**,
  **888** solids (4 NPTH 3.0 mm pads consumed by their own hole) and its own Gerber flashes match:
  140 + 278 = **418** `.GTL`, 135 + 278 = **413** `.GBL`.
  **The import digest moves by tags only**: `882dc44f…c5d0906` → **`9e7a4b0c…a0fda37`** (182 entities gain
  one key; entity count 1519 and every DRC counter unchanged) — the pin in `test_pcb_padstack.cpp` is
  **updated**, not removed, and the older `882dc44f…` citations are marked as the values of their day.
  Proofs: `scripts/pcb3d-proof.sh` **97 checks ALL GREEN** in release (80 headless — including the `.DRR`
cross-check — plus the window), suite
  927 cases / **27 508 assertions** / 0 failed, `build/debug` and `build/release` rc=0. Named limit: the
  hole is ported as its **round diameter** (both reference boards state round holes only, per their
  `.DRR`); a slotted hole's shape (Pads6 sub-record 6) is not distinguished. Side effect named, not
  implemented here: FOOTCHECK and the DRC can now read the board's own drill instead of only the footprint
  library's.

- **`PCB3D … COPPER` — the board in 3D, level 2: the copper extruded (LIB-11, card `t_831754cf`).**
  LIB-8 composed the substrate and the component bodies and named the copper out of scope; this closes
  it. `PCB3D COPPER` extrudes **every copper object the board draws** — tracks and arcs (the drawn width
  swept round, Gerber's round aperture, built as one exact stadium per segment), pads at their **real
  outline on each layer** (`pcb::padGeometry`, the DRC's own function, so a per-layer `pcb.padstack`
  table gives the copper that layer actually has), vias across the span `pcb.via_layers` states, fills,
  and pours (`region` islands with their `region_hole` cut-outs **subtracted from the island that
  contains them**, the writer's containment rule) — as **films posed on the board's faces**: the top
  copper on `z ∈ [0, +t_cu]`, the bottom copper under `z = −t`, an inner layer where the board's own
  stack puts it (and named as buried), `t_cu` being the stack's copper thickness (**1.4 mil = 0.03556
  mm** on both reference boards, never invented). A through pad (code 74) and every via are **one solid
  from film to film**, i.e. through the whole thickness. Each layer takes the **CAM palette colour** of
  its layer (top red, bottom blue — distinct from the green substrate and the grey bodies) and each STEP
  solid is named `CU_TOP/TRACK`, `CU_BOTTOM/PAD`, … Measured on S5M0PCBA1: **1147** copper-role objects,
  **741 extruded into 741 solids**, **0 refused**, **406** copper-role drawings on non-copper layers
  (silkscreens and mechanical layers) **named per role and layer**, **274** pour cut-outs applied, copper
  volume per layer **125.0841 mm³ top / 123.9347 mm³ bottom** (measured as the union of the fused
  profiles, against a gross sum of 128.0529 / 125.4014 — the 2.97 / 1.47 mm³ of overlap named, not
  summed), **341.4970 mm³** of solids (the 69 through pads and 113 vias fill the 0.41148 mm between the
  films), copper box **90.0254 × 50.0254 mm** (the board plus 0.0127 mm of a 1 mil track's stroke on each
  edge — LIB-8's 0.0877 came from a **mechanical-layer drawing** and is corrected here) with the
  substrate itself unchanged at 90.000 × 50.000, and the **document digest identical** before/after
  (`882dc44f…c5d0906`). The independent cross-check is the kit's own Gerber: **297 / 200 D03 flashes** in
  `.GTL`/`.GBL` = exactly the pads + vias counted on layer 1 / layer 32. The second reference board
  (S5M0PCBB1, 1.60144 mm, 4 outline arcs) composes too: 892 solids, 4 copper arcs per layer, **449**
  drawings named, films 157.5724 / 152.0665 mm³. The one rule deciding which layers an object reaches
  (`copperLayersFor`: the code itself, or every board copper layer for 74) moved out of `Drc.cpp` into
  `pcb/LayerTable.h` so the DRC, the CAM and the 3D copper cannot answer it differently. Four defects
  were measured and fixed while writing it (each named in the code): profiles built at `zMin` then
  translated again (every solid one span too low), an OCCT cut-out wound like its island that came out as
  **extra face** (a 2 × 2 island with a 1 × 1 cut-out enclosed 5 mm² instead of 3 — the winding is now
  forced and each face's area is checked against its ring), `BRepPrimAPI_MakeCylinder::IsDone()`
  answering false on a cylinder that builds (a stated drill was silently kept), and the reference board's
  **12 tracks drawn on the multi-layer code 74**, which belong to both copper layers. Proofs:
  `scripts/pcb3d-proof.sh` **84 checks ALL GREEN** (CLI + window: same digest, STEP re-read as 770
  solids, and the TOP capture passing from green `78.5/114.8/99.1` to copper red `141.5/95.8/94.3`),
  suite 920 → **924 cases / 27 244 assertions / 0 failed**, `build/debug` and `build/release` both rc=0.
  **Named limits**: the document carries **no drill** (the hole lives in Pads6/Vias6 and is not ported),
  so pads and vias are extruded **solid** and their copper is an upper bound there — counted and named,
  and an object that *does* state `pcb.drill` has it cut; a polyline carrying **bulge arcs** is refused
  by name rather than drawn as its chords.
- **`PCB3D` — the whole board in 3D: substrate + placed components (LIB-8, card `t_7b7fd867`).** Lex's
  second point ("tout comme l'ensemble du board pour générer un rendu 3D") had no command behind it: the
  `.PcbDoc` reader **skipped `Board6` by name**, so neither the contour nor the thickness existed in the
  model. `PCB3D [<file.step>] [THICK <mm>] [CLEAR] [JSON]` composes the board — the substrate extruded
  from the document's **own** outline (`Board6`: one `u32`-length record of `|KEY=VALUE|` properties
  whose nested polygon carries `KINDn`/`VXn`/`VYn` in mil, and `CXn`/`CYn`/`Rn`/`SAn`/`EAn` for a rounded
  corner) with the thickness the **layer stack** states (`V9_STACK_LAYER<n>_*`; S5M0PCBA1 = 1.4 + 12.6 +
  1.4 + 2 × 0.4 mil = **0.411480 mm**, S5M0PCBB1 = **1.601440 mm**) — plus one body per placed component
  whose footprint states a 3D model. It is a **VIEW**: the composed solids live in a throwaway document,
  the session document's digest is captured before and after and the command refuses to report `ok` if it
  moved (`882dc44f…c5d0906` unchanged, measured outside the session and inside the window). An arc in the
  outline is flattened to 16 segments only after its centre/radius/angles are checked against its two
  ends, else **refused by name**; a board stating no stack falls back to 1.600 mm **by name**. The
  **bottom side is turned over** and the turn is *measured*: `LED_1655` sits three times on S5M0PCBA1
  (D7 top at 180°, D8/D9 bottom at 90°) and, de-rotated into the footprint frame, the bottom pads are the
  top ones with **Y negated** — a half-turn about X (`pcb/Placement3d.{h,cpp}`, now the ONE composition
  `FOOTPRINT3D` uses too). Everything is counted and named, never dropped: placed / no footprint in the
  library / no 3D model / unreadable (with designator lists), bodies that would run **into** the board
  (depth in mm) or float above it (gap in mm), substrate volume measured by OCCT **and** area × thickness.
  **The extruded copper (tracks, vias, pours) is OUT of this card**, named as level 2 for a child card.
  Proofs: `scripts/pcb3d-proof.sh` (35 checks, CLI + GUI) — outline 90.000 × 50.000 mm against the copper
  measured another way (90.0877 × 50.0254 mm, gap +0.0877/+0.0254 mm: copper overhangs the edge), ISO
  capture 153 432 off-background pixels, BOTTOM capture showing only the two bottom LEDs, `CLEAR` leaving
  5 094 pixels (cube + axes), STEP export re-read as 29 solids, and `gui-smoke.sh` 552 checks ALL GREEN.
  Suite 907 → 917 cases / +185 assertions, 0 failed.

- **The courtyard is READ off the layer the vendor drew it on, and the report names it (LIB-10, card
  `t_d6156248`).** The Altium format has no courtyard field: the rectangle is artwork on a
  mechanical layer, and which layer is a vendor convention. Measured on four real libraries:
  Altium's own `LDL1117S50R_.IntLib` draws its courtyard on **Mechanical 15** with the body on 69,
  while UltraLibrarian draws the **body** on 15 and the **courtyard** on **Mechanical 16** — and
  there Mechanical 15 is exactly the KiCad twin's `F.Fab` and 16 exactly its `F.CrtYd` (centerline
  extents; the earlier "20.10 / 23.50" numbers had the stroke width added). Reading 15 alone made
  `FOOTCHECK` refuse two good packages for standing outside their own body. `PcbLibFootprint::
  courtyardRect()` now reads both: Mechanical 15 wins when its rectangle contains the pads,
  Mechanical 16 answers when 15 is drawn but the pads fall outside it, `rejectedLayer` names the
  layer that fallback did not use, and when neither contains them the Altium default (15) is
  reported — so the control fails on a rectangle the vendor really drew, never on a layer this
  reader picked. Where it was read travels: `courtyard.layer` / `courtyard.rejected_layer` in the
  block and `index.json`, `F.CrtYd`/`B.CrtYd` from the KiCad bridge (the one format that STATES its
  courtyard), `FootprintEntry::courtyardLayer` / `courtyardRejectedLayer`, `FOOTLIB` JSON, and
  `FOOTCHECK`'s summary (`courtyard pass Mechanical 16, x[…] … ; read on Mechanical 16 (Mechanical
  15 does not contain the pads)`). Measured: `QFP50P2200X2200X160-144N` `FAIL 144 of 144` → `pass
  Mechanical 16` (margin 0.250 mm), `524265E` `FAIL 10 of 12` → `pass Mechanical 16` (margin 1.000
  mm), `B2BXHAMLFSN` and `SOT230P700X180-4N` keep Mechanical 15 (margins 0.525 / 0.250 mm) and no
  longer hide it. `scripts/importlib-proof.sh` section 8 pins all four, the named fallback, the
  never-swapped rectangle and the round trip (59 PASS / 0 FAIL, ALL CHECKS PASSED). Suite: 910
  cases / 901 passed / 9 skipped / 26 907 assertions. Named limits: a vendor
  drawing something else on Mechanical 16 would be read as a courtyard (the report says which layer
  and which margin, but cannot guess), and a `.vkd` written before this card states no layer, so no
  layer is claimed for it.

- **`pcb.plated` — a bare hole is not a plated one (LIB-9, card `t_1fe55f00`).** Two real
  UltraLibrarian archives state a mounting hole with **no copper ring**: Altium writes `plated = 0`
  (0.800 mm pad, 1.600 mm drill; 0.650/1.300 for the other), KiCad writes `np_thru_hole` — the same
  fact in two vocabularies — and `FOOTCHECK` refused both footprints for having no annular ring,
  which is what a control must not do to a good footprint. The fact now lives in the model: a
  `pcb.plated` tag (`"1"`/`"0"`) on the pad entity, written by **both** import bridges from their own
  vocabulary (Altium `plated`; KiCad `np_thru_hole`, every other kind being plated), read by
  `FootprintPad::plated` (**absent = plated**, so every earlier `.vkd` reads unchanged), and written
  back by `PcbLibWriter` — without it an Altium export would turn the bare hole into a pad with
  copper it does not have. `FOOTCHECK`'s `hole` check names the two kinds: a plated hole is judged
  (and refused) exactly as before, a non-plated one is named
  (`2 non-plated hole(s) '11', '12': no annular ring is expected`) and, when every hole is bare,
  reports `n/a` — never `pass`. Measured on the two real packages (`524265E`: `hole n/a`, was
  `FAIL 2 of 2`; `B2BXHAMLFSN`: `hole pass …; 1 non-plated hole(s) 'MH1'`, was `FAIL 1 of 3`), plus a
  full native → `.PcbLib` → native round trip where the flag survives (`scripts/importlib-proof.sh`,
  section 7, ALL CHECKS PASSED). Suite: 907 cases / 898 passed / 9 skipped / 26 814 assertions.
  Found and NOT fixed, named for a decision: UltraLibrarian draws the **body** on Mechanical 15 and
  the **courtyard** on Mechanical 16 (3/3 measured packages, exact match to the KiCad twins' `F.Fab`
  and `F.CrtYd`), while our courtyard rule reads Mechanical 15 — child card `t_d6156248`.

- **`IMPORTLIB` — a real component archive in, end to end (LIB-7, card `t_5e1cd85e`).** What
  justifies the whole LIB chantier: UltraLibrarian and SnapEDA deliver ONE component as a multi-format
  ZIP (Altium, KiCad, EAGLE, PADS, CADSTAR…), a STEP and a PDF — and a user who downloaded one had no
  way in. `IMPORTLIB <archive.zip|dossier> [<library>] [TOL <mm>] [CLEARANCE <mm>] [MARGIN <mm>]`
  works in four stages, and each one says what it found before the next acts: (1) **inventory** —
  formats with counts, the retained files with their sizes, the STEP and the PDF named, and what is
  present but NOT read by this build (KiCad 5 `.mod`, EAGLE) counted and named; a `.zip` is recognised
  by its signature, unpacked (stored + deflate) with the **CRC32 verified**, and refused by name when
  encrypted, spanned, ZIP64, or when an entry would climb out of the folder (`..`, absolute path,
  drive letter); (2) **choice by a written priority** — Altium `.PcbLib` (then `.IntLib`) first, KiCad
  `.kicad_mod` second, and when BOTH are shipped both are read and **compared** by designator (count,
  centre, pad EXTENT — not the raw size pair: a vertical oval pad is carried rotated 90° and comparing
  the raw pair invented a 1.25 mm divergence on two identical pads); a disagreement is reported, the
  diverging pad is named with both sizes, and Altium keeps the entry; (3) **the native entry** —
  `footprints/<N>.vkd`, `symbols/<N>.vkd`, `3d/<file>`, and an `index.json` MERGED (never rewritten
  blind) and DERIVED from the re-read `.vkd`s, with the trio links; subfolders because both library
  readers load every `*.vkd` of a root, and the 3D reference is `../3d/<file>` because it is relative
  to the `.vkd`; the body is bound by a named rule (the stated reference when the archive carries it →
  an embedded `.IntLib` body inflated → the archive's single STEP by stated convention → otherwise NO
  model, with the reason); an entry the package cannot complete is **named INCOMPLETE**, never
  completed by invention; (4) **`FOOTCHECK`** on what was imported, failures REPORTED, never repaired.
  Measured on real packages: the UltraLibrarian STM32H723ZGT6 (144 pads in both formats, 144
  designators, max centre/size delta 0.0000 mm — agree; 144-pin symbol; STEP bound by convention;
  entry complete; the trio resolves from the OUTSIDE through `FOOTLIB` and `SYMBLIB`), the real
  divergent `524265-E` (pad 11: 0.800×0.800 mm in Altium vs 1.600×1.600 mm in KiCad, centres identical
  — DISAGREE), the SnapEDA `SM02B-SRSS-TB` (KiCad only, no `.PcbLib`, stated `${KIPRJMOD}` reference
  bound to the shipped STEP, entry INCOMPLETE), and two genuine SamacSys ZIPs (one imported from its
  KiCad footprint, one REFUSED by name with the formats it does hold and nothing written). A
  14-component measurement campaign found 12 agreements at 0.0000 mm and 2 real vendor divergences —
  the comparison is not a rubber stamp. Two facts the card NAMES and does not fix (they belong to a
  separate card): a pad's PLATED flag is read by the `.PcbLib` reader and dropped by the bridge, so a
  bare mounting hole (Altium 0.800 mm pad / 1.600 mm drill, KiCad 1.600/1.600 — both mean "no copper
  ring") is refused by the hole check; and the real STM32 footprint's Mechanical-15 rectangle is
  20.000×20.000 mm for pads reaching ±11.476 mm. Also fixed in passing: `scanFootprintLibrary` never
  read the `model` object of an index entry (so an indexed library answered "no model" where its block
  carried one) — it now reads it through the same `footprintModelFromMeta` as the block. Suite: 904
  cases / 900 passed / 4 skipped / 27 032 assertions; `scripts/importlib-proof.sh` all checks pass.

- **`FOOTCHECK` — validate a footprint before it enters a board (LIB-6, card `t_337ef45f`).** A library
  that applies no rule to its own footprints manufactures wrong boards in series, so the control is
  five checks by name, each with its own verdict (`pass`/`FAIL`/`n/a`), its counters and its lines:
  `clearance` between pads (a library states no nets, so every pad is its own net), `hole` (a drill
  must fit inside its pad's inscribed circle, `MARGIN <mm>` for a required ring), `courtyard` (present
  and containing every pad — WHERE it sits comes from the block's min corner when it states one, since
  an imported courtyard is often NOT centred on the anchor, and a block that states only w/h is read
  as centred and the report says so), `pad1` (present exactly once; zero and two are both failures)
  and `height` (declared vs the 3D body's Z extent; a stated model that does not resolve leaves the
  check `n/a` with its reason, because a `${KICAD9_3DMODEL_DIR}` path is not a footprint defect —
  `FOOTPRINT3D` is what refuses it by name). The clearance threshold is READ, never softened: `CLEARANCE <mm>`, else the open board's
  design model through `pcb::requiredClearance` — PCBDRC's own chain, quoted with the rule that
  answered — else the Altium default 10 mil quoted AS a default; the comparison uses
  `pcb::kDrcToleranceMm` so a gap the board would accept is never refused. **The drill was not in the
  model** (`PcbLibBlock` and `KicadModBlock` dropped it: "the drill is not carried here"), so a pad
  now carries `pcb.hole` (mm) in both bridges, `FootprintPad::holeMm` reads it, and the `.PcbLib`
  writer writes it back — without that a through-hole part exported as a surface pad. Measured:
  `R_0603` passes at 0.850 mm, `SOT23` at 1.200 mm with a courtyard exactly its pads' extent (margin
  0.000 decides the 1 nm measurement tolerance), and on the real `S5M0PCBA1.PcbDoc` the threshold is
  0.1016 mm "by rule 'Clearance' of set 'altium-import' (pad/pad)". Five single-fault fixtures are
  each refused by their own check and by it alone; one fixture carrying all five fails all five; two
  runs print the same lines in the same order. Two real footprints also taught the model two things it
  had wrong: layer 74 is "every copper layer" but not `isCopperLayer()`, so a through-hole pad used to
  fall outside the copper and the clearance check measured nothing; and the courtyard needed its
  origin (`x`/`y` beside `w`/`h`, written by both import bridges) — without it a KiCad
  `PinHeader_1x02` was refused while being perfectly good. Both now pass:
  `PinHeader_1x02_P2.54mm_Vertical` 4/0/1 (0.840 mm, courtyard `x[-1.770,1.770] y[-4.320,1.770]`),
  and the real `SOT230P700X180-4N` from `LDL1117S50R_.IntLib` 4/0/1 with 1.370 mm, courtyard
  `x[-4.255,4.255] y[-3.500,3.500]` and its declared 1.800 mm confronted to the embedded STEP. Suite:
  894 cases / 890 passed / 4 skipped / 26 877 assertions.

- **The 3D body of a footprint: the reference, the STEP, the placement (LIB-5, card `t_86a5916b`).**
  Neither footprint format stores geometry — both store a **reference** (a path) plus a placement,
  and nothing in the repository linked the two. `pcb/FootprintLib.h` gains `FootprintModelRef`
  (`path`, `scale`, `offset`, `rotation`, plus Altium's `rotation2d`/`model_type`/`checksum`/`id`
  as provenance), carried in `BlockDef::meta["footprint"]["model"]` — distinct from `model3d`, which
  is the TRIO's canonical NAME — and read back by `pcb::footprintModelMeta`/
  `footprintModelFromMeta` (one writer, one reader, so a bridge cannot drift). Both forward bridges
  fill it (`PcbLibBlock`, `KicadModBlock`) and both inverse bridges write it back out
  (`PcbLibWriter`, `KicadModWriter`), so the gateway carries the third leg in both directions.
  `IMPORTPCBLIB <f.PcbLib|f.IntLib> [folder|<out.vkd>]` is the Altium way IN that was missing — one
  native `.vkd` per footprint, re-read before the command says it worked — and it **inflates the
  embedded zlib STEP body** into `<folder>/3d/<footprint>_<model>` (or copies an external model that
  sits beside the source library) so the reference resolves. `FOOTPRINT3D <name> [MEASURE] [JSON]
  [TOL <mm>]` loads the referenced STEP, applies the footprint's own `T(offset)·Rz·Ry·Rx·S`, measures
  its bounding box in the footprint frame, confronts its height to the footprint's declared height
  against a WRITTEN tolerance (signalled beyond it, never corrected) and places one body solid per
  model solid at every board component whose Components6 PATTERN names the footprint (bodies tag
  `pcb.body3d`+`pcb.comp`, no `pcb.role` so copper consumers never see them; placing twice replaces,
  one UNDO takes it back). "No model" is an ANSWER (`stated:false`), not a failure — and
  `FOOTLIB JSON` publishes `model`/`model_resolved`/`model_present` so the index says it too.
  Measured on the real `LDL1117S50R_.IntLib`: 162 298 bytes of STEP inflated, 6 solids, footprint-frame
  box **6.998 × 6.500 × 1.800 mm** and the vendor's declared 1.800 mm matched to 0.000 mm. Named
  limits: a bottom-side part is placed without the flip (the convention is not measured), Altium's
  planar `MODEL.2D.ROTATION` is carried but not composed, and a `.PcbLib` export states the model as
  a NAME with `EMBED=FALSE`. Suite: 887 cases / 883 passed / 4 skipped / 26 689 assertions.

- **The symbol library gateway: `.SchLib` and `.kicad_sym`, read AND written (LIB-4b, card
  `t_14e71310`).** The component trio was missing its schematic half. `core/io/altium/SchLibIo.{h,cpp}`
  reads and writes Altium symbol libraries — MS-CFB container, one storage per symbol, the
  `u32`-header framing whose low 24 bits are the payload length and whose high byte is the format
  flag (0 text, 1 binary: reading it as a plain length turns the first pin into a 16 MB record), the
  component/parameter/designator/implementation records, the drawing records, and the BINARY pin
  record (code 0x02: packed struct + five Pascal strings, eight-value electrical type, orientation,
  `1/100 in` geometry). `core/io/kicad/KicadSymIo.{h,cpp}` does the same for `.kicad_sym` (versions
  20211014/20220914/20231120/20241209, any other REFUSED by name; `extends` without a base REFUSED;
  Y is UP here, unlike a footprint). `core/io/SymbolBridge.{h,cpp}` is the ONE translation into the
  native model — pins as `sch.role="pin"` polylines with `sch.pinnumber`/`sch.pinname`/`sch.elec`/
  `sch.pindir`/`sch.pinlen`, body as ordinary entities, `DESIGNATOR`/`VALUE`/`FOOTPRINT` as
  `ATTDEF`, the tag bag in `BlockDef::meta["symbol"]`. `IMPORTSCHLIB <f.SchLib> [folder]`,
  `IMPORTKICADSYM <f.kicad_sym> [folder]`, `EXPORTSCHLIB <out.SchLib|folder> [name …]` and
  `EXPORTKICADSYM <out.kicad_sym|folder> [name …]` live in the single `CommandProcessor`. The
  writers are their readers' inverse (re-read before writing, every symbol must return identical,
  the bytes are a fixed point); what the format cannot state is legalised then named (a 0.900 mm
  text becomes 0.889 mm — `SIZE_n` is an integer). `sch::PinRole` gains `open_collector` and
  `open_emitter` because both formats carry them (the reference corpus has 7 and 9). The TRIO link
  travels: the symbol's footprint (`RECORD=45 MODELTYPE=PCBLIB`, KiCad's `Footprint` property) lands
  in the block's FOOTPRINT AttDef, so `SYMBLIB` prints it and `SYMBLIB JSON` publishes it with
  `footprintInLibrary`. Measured on one real UltraLibrarian archive (STM32H723ZGT6,
  `OpenVVVF/Hardware` @14a6a1a3): both symbol formats read **144/144 pins with the SAME pin-table
  digest** `9184502e94d4`, `kicad-cli 9.0.8` parses and plots our `.kicad_sym`, `altium_monkey`
  (independent implementation) reads our `.SchLib` (144 pins, implementation
  `QFP50P2200X2200X160-144N`), and the footprint of the SAME archive resolves the trio link.
  `scripts/symbol-gateway-proof.sh` re-runs the chain. Suite: 880 cases / 876 passed / 4 skipped /
  26 576 assertions.
- **The SECOND gateway: a `.kicad_mod` is now read AND written (LIB-4, card `t_7a563ae5`).**
  `core/io/kicad/KicadModIo.{h,cpp}` reads KiCad footprints in BOTH syntax generations — the legacy
  `(module … (tedit …))` form (KiCad 5) and `(footprint "…" (version N))` (KiCad 6+, versions
  20211014/20221018/20240108/20241229; any other version is REFUSED by name, never guessed) — with
  pads (`smd`, `thru_hole`, `np_thru_hole`, `connect` × `circle|rect|oval|roundrect|trapezoid`,
  sizes, positions, rotations, round or oval drills with their offset, named layers, round-rect
  ratio, trapezoid delta), graphics (`fp_line`, `fp_arc` in both forms, `fp_circle`, `fp_rect`,
  `fp_poly` with its fill), texts (both `fp_text` and KiCad 9's `(property "Reference" …)`), the 3D
  link (`model` + offset/scale/rotate), `attr`, `descr`, `tags` and the height. `IMPORTKICADMOD
  <f.kicad_mod> [out.vkd]` reports the read footprint and, with a second argument, writes it as a
  NATIVE library document and re-reads it (same pads, positions to 1 nm).
  `core/io/kicad/KicadModBlock.{h,cpp}` is the bridge into the one geometry model (pads through
  `pcb::padGeometry`, the same entities `PcbDocIo` writes), and `core/io/kicad/KicadModWriter.{h,cpp}`
  is the way back out: `EXPORTKICADMOD <out.kicad_mod|folder> [name …]` writes the native
  `share/footprints` blocks, re-reads the file, writes it again and reports `verified` only when the
  bytes and the digest are unchanged — a refusal writes no file. Two measured facts fix the frame:
  KiCad stores Y DOWN and the document draws Y UP (one flip), while ANGLES are NOT flipped (measured
  against KiCad 9's own SVG plot: `(at 0 0 30)` is 30° counter-clockwise on screen); and the format
  states no height, so ours travels in `(property "Height" …)`, which KiCad 9 parses and preserves
  verbatim. Named limits, never silent: a round-rect pad is carried as a RECTANGLE with its radius
  quoted (the rule `PcbDocIo` already applies to Altium's rounded pads — exactly an oval when the
  radius is half the short side), a trapezoid pad is refused, a drill is not carried (the document
  states an outline), and the 3D model stays a REFERENCE (card LIB-5 owns the native field).
  The s-expression grammar now lives in ONE place (`core/io/SexpRead.{h,cpp}`, extracted from
  `io/KicadSchIo.cpp`) so the schematic and footprint readers cannot drift apart. Third-party judge —
  `kicad-cli 9.0.8`: it parses, re-emits (`fp upgrade --force`) and plots (`fp export svg`) the
  files we write, and its own parse of the SnapEDA reference
  `SOP65P490X110-8N.kicad_mod` (sha256 `8a638d02…6832`) agrees with our reader pad for pad —
  **8/8, worst delta 0.000000000 mm** (`R_0603` 2/2, `SOT23` 3/3). Round trip on the real vendor
  file: read → write → read = **same digest** (`ea729227…5a7d`). Suite 868 cases · 864 passed ·
  4 skipped · 26 429 assertions · 0 failure; `PCBDRC` on `S5M0PCBA1` unchanged (width 400 objects /
  0 violation, clearance 1 110 objects / 259 066 pairs / 0 violation).

- **A `.PcbLib` can be WRITTEN: the Altium gateway now runs both ways (LIB-3, card `t_fef5ce0b`).**
  `core/io/altium/PcbLibWriter.{h,cpp}` turns the reader's own result back into a library, and
  `EXPORTPCBLIB <out.PcbLib> [name …]` (or a folder: one `<NAME>.PcbLib` per pattern) writes the
  native `share/footprints` blocks through the inverse bridge `pcbLibFootprintFromBlock` — pads
  recovered by `pcb::padFrame`, the inverse of `pcbGeometry`, never a private copy of the numbers.
  Each record is written at exactly the length the reader states (arc 45 bytes, track 33, text 35,
  fill 37, pad 110 — or 120 when the pad states a hole rotation and a layer range —, region
  22 + ring, model 22 + properties); the bytes the reader does not decode are ZERO, and what cannot
  be stated faithfully is REFUSED by name (a region that counts holes, an embedded 3D body without
  its bytes, a pad with no designator, a name that is not Latin-1 or is duplicated, `|` inside a
  property field, an empty library) — a refusal writes no file. The library is written in CONTAINER
  order (`altium::cfbNameCompare`, now the single definition of the MS-CFB search rule), which makes
  the output a FIXED POINT: the file is re-read after writing and written again, and the command
  reports success only when the bytes match. `pcbLibFootprintDigest` states a footprint's identity
  at the format's own resolution (1 nm, 1e-4 degree) and `pcbLibFootprintDigestLines` says which
  field moved; the read result now also carries the 3D body's bytes (`PcbLibModel::body`) so a
  copied library keeps the vendor's STEP stream instead of a reference to nothing. Measured:
  `SOT230P700X180-4N` read from `LDL1117S50R_.IntLib` (sha256 `7299eeea…c55`), written to a new
  `.PcbLib`, read again → **same digest** (`a8929543…bf57b`), 4 pads at 1 nm, same height and
  courtyard, body byte-identical; `R_0603` and `SOT23` exported from `share/footprints` and verified
  (7-Zip reads the produced container: 10 streams). Suite 860/856/4/26 177 in Debug and
  `ctest` Release 860/860; `PCBDRC` on
  `S5M0PCBA1` unchanged (width 400 objects / 0 violation, clearance 1110 objects / 259 066 pairs /
  0 violation).

- **`comp.add` applies: a schematic part is poured onto the board from its Altium footprint
  (PCB-ECO3-applique, card `t_b2749249`).** The one ECO entry that could never be applied now is.
  `ECODIFF <sch> LIB <file.PcbLib|.IntLib> [AT <x>,<y> [ROT <deg>]]` names the footprint library and
  where an added part goes (a schematic states no board coordinate, so `AT` is required and its
  absence is a NAMED refusal — without `LIB`/`AT` the old counters are preserved exactly: 46 entries,
  26 applicable). The geometry is read once and poured through the **one** block model:
  `io/altium/PcbLibBlock.cpp` turns a `PcbLibFootprint` into a `BlockDef` (pads through
  `pcb::padGeometry` — the .PcbDoc reader's own outline — arcs as the reader's 16-segment polyline,
  tracks/fills/regions/texts as the reader's entities), and `pcb::insertPcbLibFootprint` places it with
  the same `pcb.comp`/`pcb.pad`/`pcb.net=""` tags and the same `Components6` row as `FOOTPRINT`, in ONE
  transaction. The pattern's pad NAMES are compared to the sheet's pins before any pour (a pattern
  whose pads are not the pins would place an unconnectable part). `pcb::padShapeFromAltium` is now the
  single definition of Altium's shape codes (reader, mask apertures, bridge). Measured on
  `S5M0PCBA1` ↔ `S5M0PCBA1.SchDoc` with `LDL1117S50R_.IntLib` (sha256 `7299eeea…c55`): 27 applicable
  with `LIB`+`AT` (26 without), `ECO APPLY comp.add:VREG-5V` → 1 applied / 0 refused, +21 entities,
  pads at (84.985, 80.300), (84.985, 78.000), (84.985, 75.700), (91.015, 78.000) for a placement at
  (88,78) — anchor plus the library's own offsets; `UNDO` restores the entity digest; `PCBDRC` 0
  before / 0 after. The DRC does **not** measure a net-less pad, so the placement was judged
  separately with the part's nets attached: 1122 objects / 266 147 pairs / 0 violations (vs 1110 /
  259 066 before). Suite 856/852/4/25 983 in Debug and Release, `ctest` Release 856/856.

- **The `.PcbLib` reader is judged on geometry by a fixture we generate (IO-PCBLIB-fixture).** The
  Altium library test no longer leans on the vendor sample for the numbers it asserts:
  `tests/test_pcblib.cpp` builds a second `.PcbLib` with our own `CfbWriter` — footprint `QUAD-TEST`,
  four pads with **invented, pairwise-distinct** sizes (2.54 × 1.27, 1.905 × 0.635, 1.27 × 2.54,
  3.81 × 2.54 mm) on a 5.08 mm square placed **off-centre**, so the pad centroid is (5.08, 3.81) and
  not the origin — and asserts what the reader returns: designators (never indexes), sizes on all
  three stacks, shapes, **relative positions**, the anchor at (0,0) and `padBounds`. No byte is
  committed: the fixture is written at run time, twice, and both runs must agree. CI needs no
  proprietary file — `ctest` is 853/853 in Release, the real-vault case skipping there. Mutation-checked:
  swapping two pad sub-record offsets in the reader fails 3 of the 6 `[pcblib]` cases.

- **A native footprint library: `share/footprints`, the trio link, `FOOTPRINT` and `FOOTLIB` (LIB-1).**
  The board half of the library — the twin of `share/symbols` — now exists. A footprint **is a
  `BlockDef`** in a `.vkd` of `share/footprints`, whose pads are exactly the entities the `.PcbDoc`
  reader already writes (`pcb.role="pad"`, `pcb.pad`, `pcb.layer`) built through `pcb::padGeometry`,
  the function the importer and the DRC already share: there is **no second geometry model**. Its
  metadata lives in the block's own tag bag — `BlockDef::meta` (a `QJsonObject`, persisted in a new
  `meta` column added by `ALTER TABLE`, read back with a two-tier `SELECT` so a `.vkd` written before
  the column still opens) — stating name, height in mm, courtyard, reference layer, prefix, tags, and
  the **trio**: the symbol and the 3D model it belongs with. `share/footprints/index.json` is
  **derived**, not hand-edited: `tools/footprints-gen.cpp` (`footprintc`) writes each `.vkd`, then
  **reads it back** and builds the index entry from the document, so an index that contradicts the
  files cannot be produced. Two footprints ship — `R_0603` (two 0.80 × 0.95 mm pads on a 1.65 mm
  pitch, height 0.5 mm, courtyard 3.10 × 1.60) and `SOT23` (three 0.60 × 0.70 mm pads, 0.95 mm lead
  pitch, height 1.10 mm, courtyard 2.80 × 2.60) — and the trio names resolve in `share/symbols`
  (`R`, `REG3`). `FOOTPRINT <name> <x>,<y> [rot] [mirror] [designator]` pours a part onto a board as
  a **set of flat entities tagged `pcb.comp`** (the M3 definition: what Connectivity, NetIndex, DRC
  and the Gerber writer actually read) in ONE transaction — one `UNDO` takes back pads, silkscreen and
  the designator text. Measured: `FOOTPRINT R_0603 100,50` puts the pads at x = 99.175 and 100.825
  (1.650 mm apart), `FOOTPRINT SOT23 120,50 90 X Q3` writes three pads, 17 entities, and creates
  `PCB_Cu_Top`/`PCB_Overlay_Top` on demand. `FOOTLIB [name]` / `FOOTLIB JSON [name]` mirror
  `SYMBLIB` exactly, trio links included. Suite: 852 cases / 848 passed / 4 skipped / 25 809
  assertions / 0 failure (base in the same binary 838 / 834 / 4 / 25 572); `build/release` rebuilt.
  No third-party format is read or written here: pouring a `PcbLibFootprint` into the same `BlockDef`
  is the next card.

- **An Altium footprint library is read: `.PcbLib` and `.IntLib` (IO-PCBLIB).** The ECO's `comp.add`
  refusal names a footprint the board does not carry (`SOT230P700X180-4N` for `VREG-5V`), and until
  now nothing could answer it. `core/io/altium/PcbLibIo.{h,cpp}` reads a `.PcbLib` (the existing CFB
  container) and an `.IntLib` (one prefix byte + a zlib stream that inflates to a `.PcbLib`, zlib is
  now a link of `vikicore`), and states for every footprint its **name**, its **pads** (designator,
  size, position in the footprint's own frame, hole, shape, rotation, layer), its **drawn contour**
  (tracks, arcs, fills, regions, texts) and its **anchor** — the library origin, never an invented
  centroid. Measured: `LDL1117S50R_.IntLib` (sha256 `7299eeea…c55`) holds `SOT230P700X180-4N` with
  4 pads — `"1" (-3.015, 2.300) 1.98×0.93`, `"2" (-3.015, 0.000)`, `"3" (-3.015, −2.300)`, the
  `1.98×3.23` tab `"4"` at `(3.015, 0.000)` — 14 tracks on three drawn layers, two pin-1 marker
  circles, and a `Library/Data` that is **not** a footprint table (it is the library's layer stack;
  the footprints are the container's root storages). The result is a READ RESULT, not a footprint
  model: it carries what a `BlockDef` needs (name, pads, artwork, height, courtyard, copper side) and
  the 3D model as a **reference** — `step_temp.STEP`, its GUID, and the zlib body stream beside it —
  never as geometry. Two fields the format does not state are derived and named: the courtyard is the
  Mechanical 15 rectangle (Altium's default template) and the copper side comes from the pads; each
  answers "no" instead of a zero-sized/false answer. Suite: 838 cases / 834 passed / 4 skipped /
  25 572 assertions / 0 failure (base in the same binary 833 / 829 / 4 / 25 414). Nothing is placed
  yet: wiring this reader into `comp.add` is the next card, and no existing behaviour moved.

- **A part's footprint is read from its implementation list, not only from a parameter
  (PCB-ECO2).** `SchDocIo` filled `sch.compfp` from a `RECORD=41 NAME=Footprint` parameter alone.
  `S5M0PCBA1.SchDoc` states **zero** such parameters and **44** component records that name a
  pattern the modern Altium way: `RECORD=1` ← `RECORD=44` (implementation) ← `RECORD=45` (model,
  `MODELTYPE=PCBLIB`, `ISCURRENT=T`). The reader now walks that chain — the current PCBLIB model
  wins, a stale one is a fallback, the `Footprint` parameter keeps precedence when a sheet states
  both — so **44/44** parts state a footprint where **0/44** did. The ECO's `comp.add` refusal was
  therefore a **false statement** ("the sheet states no footprint for 'VREG-5V'"); it now names the
  pattern the board is missing: "its pads come from the footprint `SOT230P700X180-4N` (`.PcbLib`),
  which no document here carries". **`ECODIFF` on the S5M0 pair does not move: 46 entries,
  26 applicable, 0 `fp.chg`** — and that is the finding: with the names read, **41** of the 43
  designators the two sides share state the **same** pattern and **0** state a different one, so
  the "are those 28 renames or real geometry divergences?" question the previous card opened has no
  object on this pair. What is missing is the geometry of **one** footprint, not of a class.
  Suite: 814 cases / 810 passed / 4 skipped / 21 758 assertions / 0 failure (base 813 / 809 / 4 /
  21 749); the new case fails without the fix.

- **The fill's clearance subtraction runs its pave filler in parallel (PCB-FILL-CUT).** `cut()` keeps
  the PCB-FILL-SPEED packing — one `BRepAlgoAPI_Cut` per lot of box-disjoint tools, 11 on `Z1` — but
  each of those booleans now runs on all cores (`SetRunParallel`). On `Z1` of `S5M0PCBA1`, release,
  both packings in **one binary and one run**: `computeFill` **33 242 ms → 22 475 ms (1.48×)**, the cut
  phase **31 496 ms → 20 974 ms (1.50×)**, with the **same digest `179442702f8c0d9f`, area 3 328.6890
  mm², 6 islands, 37 holes, 11 booleans** and the same per-island orphan verdict; the four dense zones
  keep the sequential engine's digests, 0 DRC violation, 1 island, `closest 0.1016`. The packings the
  card proposed are measured and dead: one `Cut` against a **compound** of all 1 775 tools answers in
  9 517 ms and is **wrong** (832 islands, 3 727.8476 mm² — a compound of overlapping faces is not their
  union, the PCB-POURS-B residue); one `Cut` whose **tool list** holds all 1 775 is right and costs
  103 533 ms (3× the lots); `SimplifyResult` and `SetFuzzyValue(1e-4)` move the digest, and `SetUseOBB`
  / `SetToFillHistory(false)` / `SetNonDestructive(false)` change nothing. Engines stay reachable with
  `VIKICAD_FILL_CUT=lots|multi|sequential`, and `VIKICAD_FILL_CUT_PROOF=1` compares the old packing
  against the shipped one in the same run. Suite: 813 cases / 804 passed / 9 skipped / 21 469
  assertions / 0 failure.
- **The orphan test asks its question in three steps instead of one distance against the whole net
  (PCB-FILL-ORPHAN).** `islandsFromShape` asked, per island, for a `BRepExtrema_DistShapeShape`
  against a compound of **every** piece of the net's copper on the layer — tracks, pads and the
  imported fill's 293 `region`/`region_hole` records. Six islands of `Z1` on `S5M0PCBA1` cost
  **121 s of the fill's 154 s**; the answers themselves were trivial. The net's copper now carries its
  **boxes, computed once**, and the test runs in increasing cost: (1) a box rules a shape out — a box
  is a majorant, it can only skip work; (2) **a vertex of a net shape inside the island's own region
  proves a null distance** (that point belongs to both), which is exact in the same direction and is
  what actually resolves the big island — `certified` on the very first candidate, a few ms. The proof
  is taken with a **0.01 mm margin** from every ring edge, because the rings are not the face (a curved
  boundary is re-sampled at 5 µm, five thousand times the tolerance): a vertex closer than that certifies
  nothing and falls through to (3) `BRepExtrema` once, on the few shapes that survived both.
  Measured in one run of one binary against
  the PCB-POURS-B engine (`VIKICAD_FILL_ORPHAN_SLOW=1`), release: `islandsFromShape`
  **112 642 ms → 39 ms**, the whole `computeFill` **146 021 ms → 33 016 ms (4.42×)**, with the **same
  digest `179442702f8c0d9f`, area 3 328.6890 mm², 6 islands, 37 holes** and the **same orphan verdict,
  island by island** (one connected plane + five slivers — `orphanVerdict`, which `fillDigest` does not
  cover). Four dense zones keep the sequential engine's digests, **0 DRC violation**, one island and
  `closest 0.1016`. The box prefilter alone pays nothing on the island that cost — its box is the whole
  board, 92 candidates out of 92 survive — and the card's second item (naming the foreign copper the
  outline covers) measures **1.36 s for 393 objects**, so it is left alone and its named list stays
  exact. Measurement hooks read the environment **on every call**: a `static` cache made the first
  proof compare an engine against itself.

- **The paste and solder-mask openings of a `.PcbDoc` pad exist at CAM (PCB-IMPORT-PASTE).** A `.PcbDoc`
  stores neither: Altium derives both from the pad as `pad size + 2 x expansion`, same shape and
  rotation, and the reader produced nothing for those layers — `PCB_Paste_Top` of `S5M0PCBA1` carried its
  4 regions and **none** of its pad openings, so a mask export was empty whatever the writer did. The
  card's own figure was also wrong: `.GTS` is the **solder mask** (184 flashes = 115 side pads + 69
  through pads), not paste — `.GTP` is the paste (114 flashes + 4 regions). The reader now resolves the
  expansion from the file's own fields (`Pads6` sub-record 5: `+86` paste manual, `+90` solder manual in
  1/10 000 mil, `+101`/`+102` the modes `0 none / 1 rule / 2 manual`) and from the board's own rules
  (`PasteMaskExpansion` 0 mil, `SolderMaskExpansion` 4 mil on `S5M0PCBA1`, scope All/All), and carries the
  result on the pad as `pcb.mask.paste` / `pcb.mask.solder` (mm or `none`). The CAM writes the opening as
  a **projection of the pad**, exactly as it projects a through pad's copper — one `G36/G37` area or one
  filled disk per opening, on the side it belongs to. Three rules the file states and the counts pin: a
  pad placed on a side takes a paste opening, a pad on the multi-layer code 74 takes **none** (69 pads, 0
  paste flashes), and a **manual negative** expansion cancels the opening (one pad at −3.9999996 mm, which
  is why `.GTP` has 114 flashes for 115 side pads). Measured on both reference boards, object for object
  against the kit's Gerbers: `S5M0PCBA1` **114 / 18 / 184 / 87** (`GTP`/`GBP`/`GTS`/`GBS`), `S5M0PCBB1`
  **88 / 83 / 140 / 135**; whole layer through gerbv: dhash **25 / 10 / 15 / 7** out of 1024 and ink delta
  **0.26 / 0.10 / 0.11 / 0.06 pt** (the card's criteria: dhash < 30, |Δink| ≤ 1 pt). `PCBDRC` stays **0
  violation** — an opening carries no net, so no clearance or ratsnest measure takes it for copper — and
  the copper layers do not move (`.GTL` dhash 22, `.GBL` 18). They are **not** entities, and that is a
  measured decision: materializing them left the openings of a `REPOSITION`ed part behind and the
  write-then-re-read case caught the two documents diverging. Suite: **813 cases · 804 passed · 9
  skipped · 21 469 assertions · 0 failure**. Reproduce with `scripts/pcb-export-mask-proof.sh`.

- **A fill's clearance tools are subtracted in LOTS of disjoint tools (PCB-FILL-SPEED).** `cut()`
  subtracted one tool face at a time — that is what made a fill free of residue (PCB-POURS-B) and what
  made a real pour cost minutes: `Z1`'s own contour on `S5M0PCBA1` carries **1 775 tool faces**, i.e.
  1 775 booleans and **4 m 50 s** in release, which left `PCBPOLY` and `REBUILD` unusable on a real
  board. Tools whose bounding boxes do not overlap cannot interact in the boolean, so they are now
  partitioned greedily into lots and subtracted **one `Cut` per lot** against a compound; the residue
  PCB-POURS-B chased came from faces that **do** overlap, and those still never share a lot. A lot
  OCCT refuses falls back to the one-tool-at-a-time path — a faster engine may never turn a computable
  fill into a refusal. `FillResult` now **publishes** the work (`obstacles`, `booleanOps`) instead of
  asking a proof to believe it. Measured in one run of one binary, against the PCB-POURS-B path
  (`VIKICAD_FILL_SEQUENTIAL=1`), release: **1 775 booleans → 11** and **4 m 41 s → 2 m 36 s (1.80×)**
  on `Z1`, with the **same digest, area (3 328.6890 mm²), 6 islands and 37 holes**; four dense zones
  (8/47, 6/43, 9/49, 11/142 booleans) land on the **same digest as the sequential engine**, keep
  **0 DRC violation**, **one island** and `closest 0.1016` untouched. Suite: 812 cases · 803 passed ·
  9 skipped · 21 426 assertions · 0 failure. The remaining cost is **named and carded**: 121 s of
  `Z1`'s 154 s are in `islandsFromShape`'s `touches(face, own)` (a distance against the whole net's
  copper), 33 s in naming the foreign copper the outline covers — both a different mechanism.
  `scripts`-free proof: `VIKICAD_FILL_SLOW_PROOF=1 build/release/tests/vikicad-tests "fill speed proof*"`.

- **A pad and a via read from a `.PcbDoc` leave the Gerber as COPPER, on every layer they are copper
  on (PCB-EXPORT-PAD).** The reader draws a non-round pad as a closed polyline of width 0
  (`pcb.role=pad`), a round pad and a via as a `CircleEntity` of the same tag — the writer stroked
  them with a zero-size aperture, so a pad exported as its own hairline outline and a via as nothing
  at all. Measured on `S5M0PCBA1`: **6.58 pt of the top layer and 6.43 pt of the bottom** were
  missing. They are `G36/G37` areas now (a disk for a round pad or a via). Three measurements shaped
  the fix:
  1. **The layer projection was missing too.** The writer kept only the entities whose document layer
     was the exported one, so the **63 through pads** (one entity on the multi-layer code 74) and the
     **113 vias** (drawn once, span `1-32`) reached *neither* copper layer — 4 pt the fill alone could
     never recover. The CAM export now applies the rule `pcb/Drc.cpp` has always applied: a pad on 74
     is copper on every copper layer the board uses, and a via on every layer its span joins.
  2. **gerbv does not carry the interpolation mode INTO a `G36` block.** The first attempt emitted
     `G03` once and relied on the modal state; of **176** full-circle pad/via regions only the **6**
     that stated their own `G03` drew anything — the 170 others came out as zero-length straight
     lines, i.e. as nothing (the layer gained 2.5 pt instead of 6.6). Every region contour now states
     its own mode (`G01` for a polygon, `G03` for a disk), and a unit test pins it.
  3. **The object counts match the reference block for block**: one filled contour per pad and per
     via here, one flash there — **471 = 174 pour areas + 297 flashes** on `.GTL`, **314 = 114 + 200**
     on `.GBL`.
  Proof, gerbv as the only judge, whole layer against the kit's own copper:
  **`.GTL` dhash 22/1024, 80.78 % ink against 80.70 % (0.08 pt)**; **`.GBL` dhash 18/1024, 80.33 %
  against 80.29 % (0.04 pt)** — the card's criteria were dhash < 30 and |Δink| ≤ 1 pt. `PCBDRC` stays
  **0 violation**. `scripts/pcb-export-pad-proof.sh` reproduces all of it; the pour's own proof keeps
  its numbers (dhash 6 and 7/1024, 0.38 and 0.16 pt). Suite: **812 cases · 803 passed · 9 skipped ·
  21 426 assertions · 0 failure** (was 810 / 801 / 9 / 21 398). Still open, measured and carded
  apart: `PCB_Paste_Top` of the same board carries **4** regions where the reference `.GTS` has **184**
  flashes — paste pads are not synthesized from `Pads6`, which is a READER subject, not the writer's.

- **A pour read from a `.PcbDoc` leaves the Gerber as FILLED copper (PCB-EXPORT-POUR).** The reader
  writes each island of a pour's fill as a closed polyline of width 0 tagged `pcb.role=region`, and
  each cut-out as another one tagged `region_hole` — and the writer only filled `HatchEntity`. Those
  polylines went out as **strokes with a zero-size aperture**, so the ground plane was simply absent
  from the export: measured on `S5M0PCBA1`, **5.99 % ink against the reference layer's 80.70 %**.
  They are now `G36/G37` areas, in the order the Altium Gerber of that board uses: the pours that
  carry cut-outs (dark), **all** their cut-outs (`%LPC`), then the pours that carry none (dark
  again). Two measurements chose that order over the two obvious ones: nesting the holes as inner
  contours of a single region — which RS-274X allows — makes gerbv fill the block **solid** (171
  holes drawn over, the layer came out 100 % ink), and drawing every island before every hole loses
  **22 512 px of copper fingers** on the bottom layer, because a clear region erases everything
  drawn before it. A cut-out is filed under the island that **contains** it (never the one before it
  in file order, the regions come first); one that lies inside no island of its layer is **named and
  skipped**, not filled. Proof, with gerbv as the only judge: the export carries the same **3 dark +
  171 clear** `G36` blocks as the reference `.GTL` (**11 + 103** on `.GBL`), the pour alone measures
  **dhash 6/1024** and **7/1024** with **|Δink| 0.38 and 0.16 point**, the layer now carries
  **91.8 % / 92.0 %** of the reference's copper, and `PCBDRC` stays **0 violation** after the round
  trip. `scripts/pcb-export-pour-proof.sh` reproduces all of it. What is still missing from those
  layers is the **pads and vias** of the `.PcbDoc` path — they leave as hairlines too (the writer's
  own `zero-width stroke(s)` warning, 6.58 pt of the layer) — measured, carded separately. Suite:
  810 cases · 801 passed · 9 skipped · 21 398 assertions · 0 failure (was 808 / 799 / 9 / 21 380).

- **A route may cross a pour: the fill is CARVED, never re-derived (PCB-POURS-C).** Since pours
  became copper for the DRC, a new track inside an imported pour's fill was refused by name, which
  made the router unusable on the project's only real board outside the holes the file already left.
  Two families of fix were weighed and the measurement chose a third: `computeFill` on `Z1`'s own
  contour takes **4 m 50 s** (release) and does **not** reproduce the file's fill — **3 islands +
  171 holes** in the file against **6 + 37** computed, because the file carries Altium's thermal
  reliefs, which this module does not model; and marking the pour `stale` without a re-fill that
  agrees with the CAM would leave the document unexportable. So the pour keeps exactly the copper the
  file states, **minus** the clearance around the new object — the copper a re-pour would leave at
  that spot — and the carve is named: `carved 0.6239 mm² out of pour Z1 (GND, TOP) by the 0.1016 mm
  the Clearance rule asks for`. `placeSegment` accepts a candidate whose only blocker is a pour of
  another net, carves it in the same transaction, then **re-arms the guardrail** on the board as the
  carve leaves it; a candidate that still does not fit is taken back together with the carve, so a
  refusal still writes nothing. New public API: `pcb::carvePoursAround`, `pcb::restoreCarves`,
  `pcb::pourCanBeCarved`, `pcb::zoneFillIslands`, `CarveReport`, and `FillResult::carvedCopper`.
  THREE defects surfaced on the way, each now covered by a test: (1) `computeFill` **refused** any
  contour that enclosed copper of another net, so a GND plane over a routed area was impossible —
  it now carves it and names what it carved; (2) `faceFromRingAndHoles` handed `MakeFace::Add` hole
  wires running the SAME way as the outer ring (every ring is cleaned counter-clockwise), and the
  holes were then silently **not subtracted** (face area 4095.84 mm² for a 3021.10 mm² island, and a
  boolean against that face changed nothing); (3) `region_hole` records were attached to the
  *preceding* region, but a zone's records come regions-first and holes-after — they now attach to
  the island that **contains** them. Also fixed: an island's area subtracted its holes twice. Proof
  on `S5M0PCBA1`: a new `+5V_reg` track across `Z1` is accepted, `PCBDRC` **0 violation**, closest
  still 0.1016 mm, one undo restores the pour and the track; `scripts/pcb-pours-carve-proof.sh`
  shows the exported board differs from the untouched one by **203 px, 0.24 % of the layer's ink,
  inside a 3.37 x 0.51 mm window** around the 3 mm segment. That script also MEASURES a gap of its
  own, carded separately: the `.PcbDoc` → gerber path writes a pour's closed polyline as a
  zero-width stroke instead of `G36/G37` copper, so the exported layer carries **5.99 % ink against
  the reference's 80.70 %** — the ground plane is missing from the export (pre-existing). Suite:
  808 cases · 799 passed · 9 skipped · 21 380 assertions · 0 failure.

- **A poured zone IS copper for `PCBDRC` (PCB-POURS-B).** The DRC said
  `293 pour object(s) skipped: regions are read as outlines and cannot be measured`, so the fill a
  `.PcbDoc` states was invisible to the check that guards every routing card. A `region` /
  `region_hole` is now collected like any other copper object, labelled with its zone (`pour Z1`,
  `pour Z1 hole`), typed as a **fill** in the clearance vocabulary (it used to fall through to
  *pad*, which also asked the polygon fill the wrong pair), and measured **on its boundary** — the
  exact place the copper stops. `DrcReport` gains `poursMeasured` and `pourPairs`; `poursSkipped`
  now counts only what really cannot be measured (no net, or off the copper layers). The old
  warning is gone, replaced by those counts plus the limitation a boundary distance has: an object
  lying entirely **inside** a pour of another net is a short it cannot express (named in `Drc.h`,
  in the report and in the header of the check). Measured on `S5M0PCBA1`: **822 → 1110 objects,
  159 904 → 259 066 pairs (+99 162), 0 violation, closest 0.1016 mm**, 288 pours measured / 5 not;
  `S5M0PCBB1`: 1350 objects / 317 155 pairs / 0 violation / 244 pours measured. Two defects the
  measurement exposed are fixed in the same card: `computeFill` handed OCCT a **compound of
  overlapping faces** to cut in one operation and left residue where a tool crosses the contour
  boundary (measured 0.0500 mm from a track where the rule asks 0.1016, fill fragmented into 2–4
  islands) — the tools are now subtracted one at a time; and `objOnLayer` rebuilt a pad's per-layer
  outline **without closing it**, so the fourth side of a pad carrying a per-layer table was never
  measured (test that reports 0 violations before the fix, 1 after). The routing probe and
  `ACTIVEROUTE` also carried `kDrcEps = 1e-6` while the DRC compares at 2,54e-5: a guardrail
  stricter than the check it predicts refused every route on a board sitting exactly on its rule —
  all three guardrails now share `kDrcToleranceMm`. Consequence, named: a **new path inside an
  imported pour's fill is refused by name** (the fill is the file's, this build does not re-pour
  it) — card `t_608b1b55` is that follow-up. Suite: 806 cases · 802 passed · 4 skipped · 21 606
  assertions · 0 failure; `gui-smoke` 547/547.

- **A poured zone imported from a `.PcbDoc` has an OUTLINE and a NAME (PCB-POURS-A).**
  `S5M0PCBA1` carries 293 pour entities from `Regions6` (2 poured nets, 5 mechanical
  drawings) and no outline in the document, so `PCBPOLY LIST` said `0 zone(s) this
  editor owns, 293 imported pour(s)` and `REBUILD` justified itself with « their
  outline lives in Polygons6, which this document does not carry » — a lie: the
  record states it in clear (`VX0…VX12` / `VY0…VY12` in mil, `KINDn = 0` = straight
  segment, the 13th vertex closing the 12th) and the reader threw it away. The
  reader now parses that ring, **drops the closing vertex** (a `Ring` does not
  repeat its first point), attaches it as `pcb.zone.contour` to the **first**
  `region` of the pour, names every entity of it (`pcb.zone = Z1`, `Z2`, … shared by
  islands and holes), and marks it `pcb.zone.imported`. `PCBPOLY LIST` on a copy of
  `S5M0PCBA1.PcbDoc` now names `Z1` (TOP, 12 vertices, 3 islands + 171 holes) and
  `Z2` (BOTTOM, 12 vertices, 11 islands + 103 holes), both GND, and still counts the
  **5 pours without an outline**. An outline that states an ARC is refused by name
  in the import warnings (a `Ring` is points, not a curve). The fill is NOT
  replayed: `REBUILD` keeps the file's `Regions6` copper for those two zones
  (`2 named imported pour zone(s) kept`, every one of the 32 nets' digests
  unchanged), and `MOVE`/`INSERT`/`REMOVE` on an imported pour are refused by name —
  a vertex that moves while the fill stays would leave the two disagreeing, and
  recomputing the fill would move copper the CAM reference already agrees with.
  Proof: on a copy of the board, `PCBPOLY REBUILD` then `EXPORTPCBDOC` yields a file
  **byte-identical** to the export made before it (`sha256 27f4719…`, 107/107
  streams unchanged), and the same holds after a `.vkd` round trip; `gerber-ref-diff`
  32/32 green. Suite: 802 cases, 0 failed.

- **`ACTIVEROUTE … CHANGE <net|*> <layer> VIA <mm> AT <point>`: a lane's barrel
  size, so an existing board can be REPRODUCED (issue #16).** `S5M0PCBA1` carries
  113 vias in three diameters (0.4064 ×49, 0.5000 ×36, 0.6000 ×28) while its own
  `RoutingVias` rule states one (0.7000 mm, `MINWIDTH`/`MAXWIDTH` 0.3000/7.0000):
  **113 of 113** barrels differ from the rule, so a gesture sized by the rule alone
  can re-draw a board but never reproduce it. `VIA <mm>` is **optional**, so the
  rule stays what a caller who names nothing gets — the M8v gesture, byte for
  byte — and naming a size puts ONE instance number in the command, which the
  ENGINE checks against the board's own limits before anything is written: the
  `RoutingVias` `MINWIDTH`/`MAXWIDTH` range and its `HOLEWIDTH` (a barrel needs a
  wall). A size the board forbids is refused BY NAME, with the rule, the parameter
  and its value, and nothing is journaled. The DRILL stays the rule's `HOLEWIDTH`:
  the document model carries no per-via hole (measured — none of the 113 imported
  barrels exposes one), so only the diameter is an instance number. The report
  distinguishes an asked-for size from a rule-resolved one, and the refusal path
  now names its lane instead of printing `lane -1`. Proof:
  `scripts/pcb-activeroute-proof.sh` state 6 (81 checks, rc=0) — each of the
  board's three sizes is laid, measured before writing, and the pitch follows the
  barrel (0.4064 → 0.4048 mm, 0.5000 → 0.4516, 0.6000 → 0.5016), three nets
  `connected`, DRC 0 → 0, `journal 4 → 5`; after `EXPORTPCBDOC` and re-read the
  board's own histogram moves 0.5000 from 36 to 37 and nothing else moves;
  `VIA 0.2000` (a barrel with no wall) and `VIA 8.0` (above `MAXWIDTH` 7.0000) are
  refused by name with `journal 4 → 4`. Suite: 800 cases / 0 failed.

- **`ACTIVEROUTE` can be DRAWN with the mouse (PCB-M8g).** The bundle gesture
  existed and was unreachable: no keymap row, no menu entry, `InputKind::Text`
  and nothing else, so the only way to route a bundle was to type it. The command
  now has two faces that share one grammar. Typed, nothing changes. Left blank (or
  answered with a click, which means "take the defaults"), it becomes the gesture:
  the nets come from the **selection** (`SELECT` / `QUERY SELECT`), one click lays
  one guide vertex, the guide is painted while it is drawn, `Enter` validates
  (layer / mode / gap are changed mid-guide with `OPTIONS …`), `Esc` abandons it
  without writing anything (`Command::onCancel`), and `Backspace` takes the last
  vertex back. A keymap row (`pcb.route.activate` → `Ctrl+Shift+A`, group `Route`)
  puts it in the Route menu, which is built from that table — Altium prints no
  combination for ActiveRoute, so the row says the chord is vikiCAD's own. The
  canvas no longer names `PCBROUTE` in three string comparisons: it asks
  `Command::isRoutingGesture()`, which `PCBROUTE` and `ACTIVEROUTE` answer — not
  "this command takes points", because `LINE` takes points too and would be fed
  `BACK` / `NEXTLAYER` / `GLOSS`. `query ui` now returns 48 lines of command-bar
  history instead of 12, because a bundle's report is ~17 and the 12-line tail hid
  the net count and the vertex count a proof has to assert. Proof:
  `scripts/pcb-m8g-guide-gui.sh` (44 checks, green on debug and release) drives
  real mouse clicks under Xvfb and counts the pixels the preview changes
  (3 822 between the gesture and `Esc` with the mouse still), routes the three
  nets of the LED bundle `connected` at 12.2026 mm — the headless figure exactly —
  with DRC 0, one journal step and one undo restoring the digest;
  `scripts/pcb-activeroute-proof.sh` stays at 51 checks / rc=0, and the suite goes
  792 → 797 cases (19 891 assertions, 0 failed).

- **`ACTIVEROUTE` takes a lane across a layer change, and the DRC finally sees a
  via on both layers (PCB-M8v).** Measured on `S5M0PCBA1` before the card: 22 of
  its 32 nets carry copper on BOTH copper layers (227 top tracks, 173 bottom), so
  a gesture that lays the whole bundle on one layer cannot express the board it
  is routing. `ACTIVEROUTE` gains `CHANGE <net|*> <layer> AT <guide point>`: at
  that vertex the named lane's copper moves from `LAYER` to `<layer>` and ONE
  through via joins the two, sized by the board's own `RoutingVias` rule (never a
  hard-coded diameter) and written in the SAME transaction, so one `UNDO` takes
  tracks and barrels back together. The pitch between neighbours at a change is
  the BARREL's — 0.7000 mm against 0.2000 mm is 3.5x wider — asked of the same
  clearance chain (via/via or via/track, on every layer the two lanes share
  there): measured at 0.5516 mm on the reference board. The barrel is measured
  before it is written, on both layers, by `probeDisk` — a via is a disk, and the
  one-micron capsule it used to be probed as refused a via placed exactly at the
  clearance the rules ask (measured: 0.1995 mm against 0.2000 required). And the
  measurement now TRAVERSES the change: `pcb/Drc` measures a via on every copper
  layer it joins (`pcb.via_layers`), so a 1-32 barrel is no longer invisible on
  layer 32 — on `S5M0PCBA1` 113 barrels are now measured on both layers
  (clearance pairs 131 075 → 159 904) and the board stays at 0 violations, with
  the closest pair moving from a layer-1 track to a layer-32 track. A lane that
  carries a barrel is NOT glossed (the gloss would replace the node the via is
  nailed to), and the report says so. Proof: `scripts/pcb-activeroute-proof.sh`
  state 5 — the LED bundle routed with one lane diving gives three nets
  `connected`, `QUERY SELECT IsVia` 113 → 114, the barrel re-read with its two
  layers after `EXPORTPCBDOC`, DRC 0 → 0, one undo restoring the digest. The
  via's SIZE being the rule's while the file states three sizes is a decision
  left OPEN on the card (the engine takes the diameter as a parameter; the
  grammar does not spell an instance size yet).

- **`vikicad-cli --version` reports the project version instead of a hard-coded `0.1.0`.**
  The string sat in `core/Version.cpp` while `CMakeLists.txt` declared `0.2.0`, so the flag
  named nothing: a six-hour-old binary and a fresh one answered alike. The project VERSION is
  now the single source of truth (`configure_file` → `build/debug/generated/vikicad/
  VersionInfo.h`, template `core/VersionInfo.h.in`), joined by the short commit SHA the
  binary was compiled from — `{"…","sha":"98fe222","version":"0.2.0"}`. The GUI About box
  prints the same SHA. `tests/test_version.cpp` reads the `VERSION` line out of
  `CMakeLists.txt` and runs the real CLI, so a hand-typed version fails the suite.

- **`ACTIVEROUTE` routes a net with several islands instead of refusing it
  (PCB-M8c).** A `NET` names a net, not a connection: a net whose copper sits in
  N islands misses N-1 connections — the ratsnest already names every one of them
  — and each becomes a lane of its own. The net's lanes are a CHAIN (each
  connection enters the corridor from the anchor that comes first along the
  guide, the lanes are ordered on the first segment's normal, so island k's lane
  ends where island k+1's begins) and each lane follows only the STRETCH of guide
  between its two anchors. The bundle's floor is now two LANES, not two nets, so
  `ACTIVEROUTE NET NetD10_3` (three pads, two connections) is a legal request.
  Two links of the SAME net are one copper: no rule clearance is asked between
  them, so a chain that turns a corner is not pushed out of the channel its own
  pads left free. On `S5M0PCBA1`, of the 32 nets, the 9 that carry three pads or
  more (112 of the 158 named pads, 103 of the 126 connections) used to be refused
  by name; they are now planned lane by lane, and a hop that has no room is still
  refused BY NAME (net, connection, obstacle, both distances) with nothing
  journaled. Measured: `NetPIC24F_17` cut in three islands by removing two
  bottom-layer tracks is routed whole — two lanes of 11.1032 and 20.8000 mm,
  `edges=0`, DRC 0 → 0, one journal step, one `UNDO` restores the digest. Where
  Altium itself crossed on the other side, the gesture says so instead of
  pretending: the `NetD10_3 → R112.2` link has no layer-1 room under
  `NetD10_4`, so STOP refuses that one hop and leaves the board intact (the via
  that clears it is PCB-M8v's, `t_77a39afb`).

- **A route can now cross an obstacle instead of stopping at it (PCB-RT1).** The
  practitioner's hand test named one blocking gesture: « croisement d'obstacle
  (ACROSS) ». `WALKAROUND` draws ONE dogleg and refuses when that single run
  lands in other copper; `PUSHSHOVE` refuses an obstacle running ACROSS the
  candidate, because a perpendicular displacement can never clear a crossing.
  `CONFLICT CROSS` (a fifth state of `Shift+R`, after `PUSHSHOVE` — the first two
  steps do not move, IGNORE stays last) takes the hop THROUGH: the dogleg is
  retried on both sides at 1x/1.5x/2x/3x/4x the envelope the rules imply (never
  past the 25 mm limit), and when no lateral offset is free the hop dives through
  a via pair and runs on another copper layer of the board — the gesture a hand
  makes in Altium, automated. Every piece and both barrels are measured before
  the first one is written, so a crossing that cannot be measured is refused by
  name (object, layer, distance, rule) and the board is left exactly as it was:
  no half hop, no orphan barrel. Measured on S5M0PCBA1, of the 507 hops that
  `STOP` and `WALKAROUND` both refuse, 38 are clearable by a layer change, 34 by
  a wider detour, and 435 are refused by name. The route report counts the two
  apart (`crossed … WIDER detour` / `crossed … THROUGH by a layer change`) and
  the continuity is proved by the ratsnest, not by "copper was written".

- **A board selection is now enough to place parts (issue #15).** `QUERY SELECT
  BelongsToComponent('D10')` followed by `REPOSITION 130,13` used to be refused
  with "the cross-selection is empty — build it with SELECTPCB …": REPOSITION
  and ARRANGE only read the M3 cross-selection, while ALIGN already accepted
  the very same selection and moved the whole part. Both placement commands now
  resolve their subject with ALIGN's rule — the document selection first
  (ordered by first appearance of its entities, i.e. the click order), the
  cross-selection as the fallback — and every report prints which one was used,
  and when both are set and name different parts, that the other was not used.
  A partial selection is accepted and named ("C1: 1 of 3 entit(ies) selected —
  a component is its entity set, so the whole part moves"), objects that belong
  to no component are counted and not placed, and nothing named at all now
  prints the three routes out — `SELECTPCB …`, `QUERY SELECT …` and `PCBDRAG
  COMPONENT <ref> <from x,y> <to x,y>` — with the measured anchor of each part
  ready to be used as the drag's `from` point. `MOVE` is not the equivalent
  gesture: measured on a real board, it translates a part's six entities and
  leaves the Components6 origin where it was, so the export would name the old
  position.

- **Save no longer lies about its container (issue #14).** `connect save
  travail.pcbdoc` (and `--save-as travail.pcbdoc`) used to write the native
  SQLite `.vkd` under that name and answer `ok:true`; the damage only showed at
  the NEXT open, as "*not an OLE2 compound document*" — an Altium-shaped
  complaint about a gesture three steps earlier. The rule now lives in
  `NativeStore::save`, the single write path both channels use, and runs
  BEFORE `sqlite3_open` so a refusal leaves no file: the target must be `.vkd`
  (any case) or bare, and anything else is refused with the container, the
  extension and the cure in the message (`EXPORTPCBDOC` for an Altium board,
  `export` for STEP/DXF/STL/Gerber). A successful save now also replies
  `format:"vkd"`, so no script infers the format from the name it typed.

- **PCB selection, inspection and the F12 filter (E2).** A click on a board now
  takes what the renderer painted last — layer rank, then a pad, then a stroke
  before an area, then distance, then draw order (`render/HitTest.h`, one rule
  shared by the canvas, `PCBPICK` and `query pick`) — and the "stack" is a BOARD
  fact only: off a board the ranks are forced equal and picking stays
  nearest-first, which is what a schematic needs (a wire 1.3 mm away must not
  beat the pin under the cursor). `pcb/Inspect` answers for an object (role,
  layer + Altium number + rank, net, component, pad, raw tags), a net (pads,
  copper counts, the objects `InNet` addresses) and a component (footprint —
  now carried by the document's `pcb_components` table, the one field no entity
  tag had — layer, origin, pads, nets); the Properties dock, the status-bar
  hover line and `PCBINSPECT` all read it. `QUERY FILTER <expr>` is Altium's
  filter on top of M4 without touching M4: the matches become the selection, the
  rest is dimmed AND locked, and `QUERY UNMASK` restores the exact visibility
  digest. New GUI: a status-bar readout of the object under the cursor, a filter
  entry above the canvas (Enter / Ctrl+Enter / Escape), and `query ui` exposing
  selection, hover, filter, mask count + digest and the widget rectangles.

- **Keyboard: one declarative keymap aligned on Altium 18, and no combination inside a
  widget (E6).** `core/cmd/Keymap.{h,cpp}` holds the only chord literals in the program;
  it is seeded on first run to `~/.config/VikiCAD/keymap.json` (or `$VIKICAD_KEYMAP`),
  editable by hand, and read by the command layer, the canvas and the menus — a rebind
  moves the key, the menu entry and the gesture together, no recompile. Each row cites
  the Altium documentation page it was read from. Two actions on one chord are **refused
  by name** and both lose the combination (two QActions on one chord fire neither — the
  historic dead Ctrl+Z); a row Altium documents but vikiCAD cannot honour is a `gap` with
  its reason, listed by `KEYS` and in the Route menu, never a key that moves in silence.
  `KEYS` (the table), `KEYS <action>` (one row, with its source) and `KEYS RELOAD`
  (re-read the file without restarting). `PCBROUTE` gains the mid-gesture keywords the
  Altium keys feed — `NEXTLAYER`/`PREVLAYER` (step the board's own copper, dropping a
  via), `ANGLE`, `WIDTH` (mm, or the rule's `MIN`/`PREF`/`MAX` sources), `PROPS` and
  `HOTKEYS` — and `SNAP` accepts `TOGGLE`. In the GUI: `Shift+W` width, `Shift+Space`
  corner mode, `3` width source, `Tab` properties, `Backspace` take-back, numpad `+`/`-`/`*`
  layer change with via (a bare `+`/`-`/`*` is accepted too, X11 does not always report the
  keypad), `Ctrl+L` the board's copper list, `Shift+E` object snapping, `Shift+F1` the
  shortcuts valid at this stage, outside a gesture `Ctrl+W` routing and `Ctrl+M` distance.
  No bare letter is a shortcut (`L` stays the `LINE` alias), so typing is never stolen. A
  `Route` menu built from the table shows every chord, the écarts included, and the
  context menu is the keyboard one (Menu key / Shift+F10 — a right click stays Enter).
  `query ui` now returns `menus`, `prompt`, `commandBar` and `log` so a harness reads what
  the window says instead of screenshotting it. Measured with real X11 keystrokes
  (`scripts/pcb-keymap-bench.sh`): 35 checks, all green. Reference table for humans:
  `docs/KEYMAP.md`.

- **PCB rules on screen (E4): Board Setup and the effective-rules inspector.**
  The design model (`pcb_design`: net classes, rule sets, clearance matrix,
  schematic directives) is now editable from the GUI and readable by an agent.
  `Document::setPcbDesign` is JOURNALED inside an open transaction
  (`Change::Kind::Design`), so a rule value, a set priority or a class
  membership is undone by ONE undo — the design digest comes back identical
  (`7c0422d9…` on S5M0PCBA1). New kernel surface: `core/pcb/RuleEdit.h`
  (`setRuleParam`, `setRuleEnabled`, `setSetPriority`, `setSetApplied`,
  `add/removeClassMember`, `designHash`; a parameter a rule does not carry is
  refused with the ones that exist, never invented) and
  `core/pcb/EffectiveRules.h` (`effectiveRuleRows`: every rule claiming a
  subject, in resolution order, with its origin — pcb rule of a set, rule
  applying through a net class, schematic directive — and the winner named by
  `RuleLibrary::resolve`/`resolveConstraint`; a conflict stays a conflict).
  `DesignRules::verdicts` exposes one verdict per rule so the rows and
  `resolve()` cannot drift. New commands: `PCBRULE
  LIST|SET|ENABLE|DISABLE|PRIORITY|INSPECT|DIGEST`, `PCBCLASS LIST|ADD|REMOVE`
  (quote names with spaces); `RULESET APPLY|IMPORT` and `PCBCLEARANCE
  SET|DEFAULT|CLEAR` now run in a transaction. GUI: a **Board Setup** dock
  (stack, net classes with members, rule sets with an editable priority, the
  clearance matrix as an editable 4×4 grid, schematic directives in italic) and
  an **Effective rules** dock (ordered rows, winner in bold, conflicts in red),
  every gesture routed through the single `CommandProcessor`; IPC
  `boardsetup state|tab N|capture PATH` and `ruleinspector state|capture` expose
  the panels' own numbers and capture the panel itself. Measured on S5M0PCBA1:
  37 rules in force, 15 classes, 1 applied set — the same numbers `PCBRULES`
  prints; the inspector's winner equals `PCBRULES NET`'s; setting the Width rule
  to 5 mm turns `PCBDRC` from 0 into 400 violations and one undo restores both
  the digest and the verdict. `gui-smoke.sh` is green (483/483 checks on the
  merged base, 34 of them the new `e4:` block). Suite: 651 cases / 647 passed /
  4 skipped / 12 714 assertions.

- **Schematic↔PCB link, visible (E5).** The engine of M3 (`core/pcb/CrossSelect`)
  reported the link to a terminal; it is now a thing you SEE. The central area
  is a splitter: the edited document on the left, the other side beside it in a
  second, READ-ONLY canvas on a second `Document` (no second processor, no
  second window, nothing persisted). One funnel mirrors an ordered designator
  selection into both selections — fed by a click in either canvas and by the
  commands. New commands: `XLINK [<file>]` (the diagnostic in words: matched /
  sheet-only / board-only designators, the same-part-two-spellings pairs, shared
  net names), `XSELECT REFS …|WHERE …`, `XNET <name>` (one net lit on both sides,
  counted by the same builder `NETLIST PCB` prints), `XGOTO <ref>` (centre both
  views). The gesture rule lives in core (`pcb::linkPick`): a pin/designator/
  caption means its COMPONENT, every other conductor (pad, track, via, fill,
  region, wire, net label, port) means its NET — and a pad carries both, so the
  net wins, because "click a pad to light the net" is the everyday gesture.
  Each view paints its own caption (side, file, selection, highlighted net, and
  the gap in orange, with the other side's spelling), so a screenshot carries
  the evidence. IPC: `companion FILE` / `companion -`, `pick2d X Y [companion]
  [shift] [double]` (the real gesture, not a hand-built selection), `query pick
  X Y`, `screenshot … window` (whole window), and `query ui` → `link{…}` with
  the digest EACH view computes over its own entities. Measured on the real
  S5M0PCBA1 pair: three symbols clicked in the sheet → three footprints lit,
  identical digests `2c9ffc22…`; GND lights 110 objects on the board (47 pads +
  63 copper, exactly the NETLIST PCB line) and 52 on the sheet; VREG-5V (sheet)
  vs VREG_5V (board) is badged in both views. Root-cause fix found on the way:
  `hittest::pick` only measured the distance to an OUTLINE, so clicking the
  middle of a 1.5 mm pad selected nothing and a net-less track under the pad won
  the tie — the interior of a closed copper shape now counts as a hit and a pad
  wins every tie. `gui-smoke.sh` / `gerber-ref-diff.sh` now use a per-run systemd
  unit (`vikicad-gui-$$`): a shared unit name made two harness runs on one
  machine kill each other's GUI.

- **PCB routing (E3): lay and edit copper, with the board's own rules as the only
  source of numbers.** `core/pcb/Route.{h,cpp}` + `PCBROUTE [NET <net>] [LAYER <n>]
  [ANGLE 45|90] [WIDTH <mm>] [FORCE] [VIA <layer>] <x,y>…`: with points on the line
  the route is laid in one transaction; with none, the command IS the gesture (a
  start point, a point per click, Enter or a double-click to end, Escape to abandon,
  `VIA <layer>` to change layer with the via put down, `BACK` to take back the last
  segment). The width is the Width rule's `PREFEREDWIDTH` per layer (Altium's own
  spelling; `MINLIMIT`, named as such, when no preferred width is stated), the elbow
  mode is RoutingCorners' `CORNERSTYLE`, the via is RoutingVias' `WIDTH`/`HOLEWIDTH`
  checked against HoleSize — never "the last width used", and a schematic width
  directive (M5c) widens the track when it is stricter. Every candidate segment is
  measured by `pcb::probeSegment` BEFORE it is written: a segment that would break
  clearance is refused with its numbers and nothing is mutated (`FORCE` writes it and
  the report hands the violation to `PCBDRC`). The pending segment is drawn at the
  width it will have, in MAGENTA when the probe already knows it would be refused.
  `PCBTRACKDEL [NET <name>] [<id>…]` deletes a segment or a whole net (never a pad);
  `PCBTRACKMOVE <from> <to>` moves a track END and drags the segments that share the
  node; `SNAP ON|OFF` joins `GRID` as view state. The Altium layer table moved to
  `core/pcb/LayerTable.h` so the reader and the router share one mapping. A
  double-click now ends a point-driven command, and a click answers an options prompt
  with its default. Measured on S5M0PCBA1: three segments between D10.1 and R114.1 at
  0.2000 mm, `PCBDRC` 0 violation, one undo back to the digest of before the route;
  the same gesture driven by real X11 clicks (`scripts/pcb-route-bench.sh`, 24/24
  green in debug and release) changes 1249 canvas pixels and one undo restores the
  capture to 0 changed pixels; `gui-smoke.sh` is 417/417 green. Suite 636 cases /
  632 passed / 4 skipped / 12 451 assertions.
- **PCB canvas (E1): the board opens as a board.**
  A `.PcbDoc` now lands in the 2D canvas with a layer stack that means
  something: colours and paint ranks come from the CAM palette of
  `doc/GerberRole.h` (Copper-Top red, Copper-Bottom blue, Silk yellow, bottom
  silk a distinct darker gold, mask green, drills on top) instead of one colour
  shared by both overlays and one grey shared by every mechanical layer; the
  whole bottom side paints under the whole top side; the empty constructor
  layer `0` is dropped and the top copper becomes the current layer. The Layers
  dock lists the stack outermost-first, multi-selects rows (On/Lock apply to the
  selection), and carries five object-family checkboxes. New commands:
  `PCBVIS [tracks|vias|pads|texts|regions] [on|off]` (a RENDER filter — no
  transaction, document digest unchanged, hidden objects unpickable),
  `GRID [mm]`, `LAYER <name> ON|OFF`, and `ZOOM Object`. Space+drag pans.
  `query ui` now reports `canvas{renderMs, objects, scale, gridMm,
  hiddenTypes, layerCount}`, so a latency claim is measured: 13.1 ms to paint
  the whole of S5M0PCBB1 (1657 objects, 11 layers) at fit zoom, 13.1 ms after a
  zoom, 12.2 ms after a layer-visibility toggle, 9.3 ms with the tracks family
  hidden. `scripts/pcb-canvas-fidelity.py` checks a named landmark in the
  pixels: the `BB1` designator's canvas ink corner is 0.192/0.117 mm from the
  Gerber ink corner (1.6 px at fit zoom). `gui-smoke.sh` gained a `pcb:` block
  of 25 checks; the suite is 621 cases / 617 passed / 4 skipped / 12 274
  assertions.
- **`gui-smoke.sh` / `gerber-ref-diff.sh`: pass `XAUTHORITY` to the GUI unit.**
  Under `xvfb-run` (the normal case from SSH) the harness passed `DISPLAY` but
  not `XAUTHORITY`, so the GUI could not authenticate to the Xvfb display and
  died in a core dump before answering ping.

- **Altium PCB silkscreen: the whole `Texts6` stream, at its own geometry (B1).**
  The reader used to invent one text per component — at the component origin,
  1.5 mm high, unrotated, always on layer 33 — and read no `Texts6` record at
  all. Measured against the project's own Gerber (the judge), that displaced
  every drawn designator by **4.985 mm on average on S5M0PCBA1** (15.250 mm
  worst) and **6.509 mm on S5M0PCBB1** (30.176 mm worst), and left 49 + 34
  comments and every bottom-overlay text out of the drawing. The reader now
  takes each record's absolute position (the lower-left corner of the ink
  block), cap height in mm and rotation in degrees, tags it
  `pcb.role=designator|comment|text` + `pcb.comp`, and applies the record's own
  layer (`Overlay_Top` / `Overlay_Bottom`). Residual against the Gerber, same
  method: **0.037 mm mean / 0.000 median / 0.261 max** and **0.049 / 0.000 /
  0.298**. A mirrored text keeps position, rotation and height but not the
  mirroring (`pcb.mirrored=true`, declared in a warning). Arc angles are also
  read as **degrees** now, so the 23 full circles of these boards are rings
  instead of 57-turn stars. `scripts/pcb-silk-alignment.py` reproduces the
  measurement from the `.PcbDoc` and its `.GTO`/`.GBO`. Counters that were
  already proven do not move: nets, pads, copper objects and `PCBDRC`
  (0 violations, closest pair 0.1016 mm on both boards) are identical; only
  `silk texts` (49 → 98, 36 → 80) and `entities` change.

- **Gloss / retracing of a route selection, with a guardrail that cannot be talked
  out of (step M7, the last item of R1's top five; the Ctrl+Alt+G gesture Altium
  has and KiCad 9 does not have at all).** `core/pcb/Gloss.{h,cpp}` replaces a
  node where two segments of the same net, layer and width meet by the chord
  between their far ends. By the triangle inequality the length can never grow —
  a property, not a check — and a collinear node loses a fake corner and a
  segment while the copper does not move. Every refusal is counted and named:
  ANCHORED nodes (a pad, via, arc, fill or another track touches the node or the
  segments being removed — that is the topology, and the two anchor sets must be
  identical before and after); POURS (the DRC draws regions as outlines and never
  measures them, so the gloss refuses a chord that crosses a pour of another net
  itself); CLEARANCE (every candidate is measured by `pcb::probeSegment`, which
  borrows PCBDRC's exact chain — Clearance rule, set priority, clearance matrix —
  without mutating anything); a 1 mm CORRIDOR (`DEV <mm>`), without which the
  shortest path between two long segments is a diagonal across the board, i.e. a
  re-route and not a gloss; and DECLARED DIFFERENTIAL PAIRS, left intact and
  named rather than unpaired in silence. `PCBGLOSS [MERGE] [DEV <mm>] [WHERE
  <query>]` runs over the current selection or an M4 query, refuses masked
  objects, journals the whole gloss as ONE transaction and publishes the
  before/after pair plus the DRC verdict on both sides. Measured on S5M0PCBA1:
  segments 400 → 274, corners 247 → 120, length 1456.304 → 1439.227 mm
  (−17.076 mm), DRC 0 → 0 (closest 0.1016 mm), anchor nodes 126 → 126, pads per
  net identical; one undo returns the document to its import digest
  (`78678575…` → `837424dc…` → `78678575…`). On S5M0PCBB1: 361 → 299 segments,
  1874.900 → 1863.352 mm, DRC 0 → 0. The undo journal now restores a deleted
  entity to its own draw-order slot (`core/doc/Document.cpp`), so "one undo
  restores the document" holds for every command that deletes, not only for
  in-place edits. Tests: 617 cases, 608 passed, 9 skipped, 11622 assertions,
  0 failed.
- **A cross-selection shared by the schematic and the board, with placement in
  selection order (step M3, the second item of R1's top five; the continuous
  cross-select and schematic-driven placement Altium has and KiCad 9 does not).**
  `core/pcb/CrossSelect.{h,cpp}`: a board component is the SET of entities
  carrying `pcb.comp` (pads plus the designator text — a `.PcbDoc` writes no
  footprint entity), and its anchor is DEFINED as the centre of the pad bounds
  and published in every report, so the definition is checkable against the
  drawing. `CrossSelection` is an ORDERED, de-duplicated list of designators
  whose digest is a sha256 over the order (the same members in another order
  place differently, so they do not hash alike); the sorted set is published
  beside it for set comparisons. Five commands, all through the one
  `CommandProcessor`: `SELECTPCB <sch> WHERE <query>` (and `REFS …`),
  `SELECTSCH <sch> WHERE <query>` for the reciprocal direction, `REPOSITION
  <x>,<y>…` (one target per component, IN SELECTION ORDER), `ARRANGE
  <x1>,<y1> <x2>,<y2>` (row-major grid from the top-left corner, every centre
  inside, distances printed) and `CLASSPCB <name>` (a net class whose members
  are exactly the selection's nets). Sets are built with M4's query language, so
  "select that block" is a replayable expression; no schematic is ever mutated;
  `REPOSITION`/`ARRANGE` run in one transaction, so a single undo restores the
  document (proven by comparing `documentDigest()` before and after); a
  component with any masked entity is refused whole rather than half-moved.
  Measured on S5M0PCBA1: 42 GND pins name 29 designators, 28 on the board, the
  gap named (`VREG-5V` on the sheet against `VREG_5V` on the board); `C3 C1 C2`
  placed in that order lands at (20,20), (40,20), (60,20); `CLASSPCB` changes no
  `PCBDRC` verdict (400/0 width, 709 objects / 131075 pairs / 0 clearance).
  Tests: 608 cases, 599 passed, 9 skipped, 11501 assertions, 0 failed.
- **A query language over the objects the kernel models, with a reversible mask
  (step M4, the third item of R1's top five; the filter Altium opens with F12,
  which KiCad 9 does not have).** `core/query/Query.{h,cpp}`: a real lexer and
  recursive-descent parser (`And` binds tighter than `Or`, `&&`/`||`/`!`
  accepted, `'…'` and `"…"` strings with `\` escapes) over one catalogue of 25
  predicates — PCB types (`IsPad`, `IsTrack`, `IsArc`, `IsVia`, `IsFill`,
  `IsRegion`/`IsPolygon`, `IsBoardText`/`IsText`), schematic types (`IsWire`,
  `IsBus`, `IsBusEntry`, `IsJunction`, `IsNetLabel`, `IsPowerPort`, `IsPort`,
  `IsPin`, `IsSymbol`, `IsSheetSymbol`, `IsSheetEntry`, `IsSchText`) and
  membership/geometry (`InNet`, `InNetClass`, `BelongsToComponent`, `OnLayer`,
  `WithinRect`, `Like`). The addressable universe is the document's ENTITY
  TABLE — the only object the kernel models — so nets, classes and components
  are reached by membership (exactly what an Altium filter does), never as
  invented rows; `InNet` on a board reaches the CONDUCTORS on the net (pad,
  track, arc, via, fill, region), not the designator text or a pour's hole
  rings, which is what makes it agree with `NETLIST PCB` to the object.
  `WithinBoard` is deliberately absent: the board outline is not a modelled
  object, so `WithinRect` replaces it. Every failure is LOCALISED — position and
  token, never a bare "syntax error": `InNet('VBAT' And` answers
  `syntax error at 13: expected ',' or ')' after the arguments of InNet opened
  at 5, found 'And' (token: 'And')`; an unknown predicate names itself and the
  catalogue; a wrong-family predicate is an error naming both families; an
  unknown net answers 0 and says `did you mean +3V3_reg?`. `core/query/Mask.{h,cpp}`
  makes the mask a STATE: `MaskState` + `visibilityDigest()` (sha256 over
  id · layer visibility · masked, in draw order), so applying a mask and
  lifting it returns the identical digest — and the mask is non-editable
  (`SELECT`, `ERASE` and the canvas hit-test refuse masked objects and say so;
  the canvas paints them at 30 % opacity, composed layers included). New command
  `QUERY` (alias `FILTER`): `<expr>`, `SELECT`, `DESELECT`, `OBJECTS`, `ZOOM`,
  `MASK`, `UNMASK`, `MASKSTATE`, `USING SELECTED <expr>` (composition: one
  query's result is the next query's scope), `PREDICATES`, `HISTORY`,
  `FAV ADD <name>` / `FAV LIST` / `FAV <name>`, `SAVE` (favourites written into
  the `.vkd` as the `query_saved` meta object). Offline twin:
  `vikicad-cli query FILE --filter "<expr>"`, which answers
  `{count,ids,objects,warnings}` and makes a bad expression an `E_QUERY` error
  with exit code 1. Ten real queries on the two S5M0 boards and the S5M0
  schematic are cross-checked against the independent counts `NETLIST` already
  produced (202 pads; GND 47 pads / 63 copper; +3V3_reg 76 tracks; V_batt 8 pads;
  +5V_reg 5 vias; GND 14 regions; 115 pads on Cu_Top by name and by number;
  685 objects in "All Nets"); GND's 47 board pads against 42 schematic pins is
  reported, not averaged. Suite 600 cases · 591 passed · 9 skipped · 11 335
  assertions · 0 failed.

- **Constraints are stated on the schematic and carried by the project document
  (step M5c, the third and last gap R1 named against KiCad 9).**
  `core/pcb/Constraints.{h,cpp}`: a directive is an ordinary `TextEntity` whose
  `extra()` bag carries `sch.constraint` (`width`|`clearance`),
  `sch.constraint.target` (`net`|`class`|`component`), `sch.constraint.name` and
  `sch.constraint.mm` — the same tag-bag discipline as the `sch.role` /
  `sch.comp` tags the importers already write — so it is visible, selectable,
  undoable, and nothing is ever written into a `.SchDoc`. The `.vkd` IS the
  project: save/open carries the directive to the board side with no ECO and no
  second copy anywhere. Resolution is a specificity ladder, with the
  disagreement always named: rank 3 = one net (or a pcb rule scoped
  `InNet(...)`), 2 = a net class, 1 = a component, 0 = a board-wide rule; the
  higher rank wins, so an `InNet` board rule outranks a CLASS directive and this
  is not "the schematic always wins"; at equal rank the schematic wins with the
  reason written down (stated intent vs current implementation); two values that
  differ are a CONFLICT carrying both values, both origins and the winner; two
  directives of the same rank that differ are a TIE — both named, neither
  applied, the board rule keeps applying. `runDrc` harvests the directives once
  per run and, when the schematic wins, takes the lower bound from the directive:
  `DrcReport` adds `widthFromSchema` and `constraintConflicts`, `DrcViolation`
  adds `fromSchema` + `schemaOrigin`, and a violation reads `too narrow width
  0.299999 mm < 5.0000 mm required by schematic directive on net +3V3_reg (entity
  1471)`. A board with no directive keeps the S6 numbers exactly. New commands
  `SCHCONSTRAINT ADD <WIDTH|CLEARANCE> <NET|CLASS|COMPONENT> <target> <mm> |
  LIST | REMOVE <entity id> | CLEAR` and `PCBCONSTRAINT SHOW [NET <net> | CLASS
  <class> | COMPONENT <ref> | ALL] | LIST | CONFLICTS` (the headless Constraint
  Manager) on all three channels. Measured: the same 0.15 mm track passes against
  the board's 0.10 mm rule, is refused once the schematic states 0.30 mm, and a
  0.30 mm track passes again; 76 of the 400 tracks of board PCBA1 are refused by
  a 5.00 mm directive and none by a 0.05 mm one; the reference `.SchDoc` is
  byte-identical after a directive is placed on the imported document (sha256
  `33e772b9…f2bb`); suite 579 cases · 570 passed · 9 skipped · 11 075 assertions
  · 0 failure (M5b baseline 572 · 563 · 9 · 10 931), no existing assertion
  touched. v1 applies `width` in the DRC; a `clearance` directive is resolved and
  reported but not yet fed to the clearance check, and the transport being the
  project document means there is no cross-document ECO.
- **The clearance matrix by pair of object types, and clearance per layer, as the
  DRC's last link (step M5b, the second of the three gaps R1 named against KiCad
  9).** `core/pcb/ClearanceMatrix.{h,cpp}` adds one distance per PAIR of object
  types — `pad/pad`, `pad/track`, `pad/via`, `track/track`, `track/via`,
  `via/via` (and `fill`, the reader's `pcb.role` vocabulary with `arc` folded
  into `track`, exactly as the DRC already treats it). An entry may be restricted
  to an exact copper layer (1..32) or to a KIND of layer — `surface` covers TOP
  and BOTTOM in ONE entry, `inner` covers 2..31, `bottom` BOTTOM only — so a pair
  whose answer does not depend on the layer is written once. Specificity is exact
  layer > kind > unrestricted, a tie at the winning rung is reported with both
  entries named and nothing averaged, and the default distance is explicit and
  optional: a pair the matrix does not name is not answered rather than answered
  with zero. `runDrc` gains an overload taking the matrix, and the matrix is
  consulted ONLY for a pair no Clearance rule answered — the chain stays
  specificity → set priority → matrix, so wiring a matrix onto a board that
  declares its own rules cannot move a measurement (a 5 mm matrix on both
  reference boards changes nothing: 0 violation, 0 pair from the matrix, closest
  pair still 0.1016 mm). `DrcViolation` now carries the PAIR and whether the
  matrix answered, so a violation reads `clearance pad/track 0.120000 mm <
  0.200000 mm required by the clearance matrix`, and the closest pair is named by
  its types too. The `.vkd` keeps the matrix under its own `clearanceMatrix` key,
  written only when non-empty so a document without one keeps the shape written
  before this change; a rules-only write carries it through untouched. New
  command `PCBCLEARANCE SHOW|SET pad/track <mm> [LAYER <n>|KIND
  surface|inner|bottom]|DEFAULT <mm>|CLEAR <pair>|ALL` on all three channels.
  Each of the six pairs is detected at 0.12 mm against a 0.20 mm entry and spared
  at 0.26 mm, with the same violating geometry producing nothing when there is no
  matrix; the same pair gets two verdicts on two layers. Suite 572 cases / 563
  passed / 9 skipped / 10 931 assertions / 0 failure, no existing assertion
  touched.

- **Rule sets are reusable, exportable objects, with a global priority between
  them (step M5a, the first of the three gaps R1 named against KiCad 9).**
  `core/pcb/RuleSets.{h,cpp}` adds `RuleSet` (name, global priority, applied /
  staged, source, and a whole `DesignRuleSet`) and `RuleLibrary`. Resolution is
  in two explicit phases: per-rule priority inside each set (S6's
  `DesignRuleSet::resolve`, untouched), then — only when two sets answer with a
  rule of the SAME priority — the set priority. The winner is always named with
  its set, and the rule it displaced is listed as `overridden`; when the sets are
  tied too, both axes are named and nothing is decided by file order. Sets are
  persisted in the `.vkd`: `meta.pcb_design` becomes version 2 and gains
  `ruleSets` while KEEPING the flat `rules` array an S6 build reads (an S6 binary
  reads a M5a document: 37 rules in 32 kinds), and a version-1 `.vkd` is lifted
  into one set named `board`. The interchange file is one set as readable JSON
  (`{"format":"vikicad.ruleset",…}`), and export → import → export is
  byte-identical with the same sha256 of the rules. An imported `.PcbDoc` now
  files its rules under the set `altium-import`; `PCBRULES` prints the sets and
  says which one a winning rule belongs to; `PCBDRC` resolves through the library
  and still reports ZERO violations on both reference boards, closest pair
  exactly 0.1016 mm. New command `RULESET LIST|SHOW|EXPORT|IMPORT|APPLY
  [PRIORITY <n>]` on all three channels; a set brought in by `IMPORT` is STAGED
  until `APPLY`, so importing a file changes no measurement by itself.

- **Net classes and design rules are first-class objects, persisted in the
  `.vkd`, and a minimal DRC measures the board against them.** `Classes6` and
  `Rules6` are read by the `.PcbDoc` importer into `core/pcb/NetClass.{h,cpp}`
  (name, KIND family, built-in / auto-generated flags, members) and
  `core/pcb/DesignRules.{h,cpp}` (RULEKIND, ENABLED, PRIORITY, NETSCOPE, the two
  scope expressions, parameters typed as lengths only where the file wrote a
  unit). `Rules6` is NOT the `Nets6` frame: each record is a `u16` TAG then a `u32`
  length, so a `u32` read takes 84 654 798 bytes on the first record and the board
  reads as having no rules at all. Net-to-class resolution names an ambiguity
  instead of taking the first claimant; rule resolution ranks by PRIORITY
  (1 = highest) and reports a tie as a named conflict instead of averaging, and
  a scope function this model does not evaluate (`IsBGA`, `(CompPinCount < 5)`,
  `OnLayer(…)`) makes the rule a non-candidate that is NAMED. The model is
  attached to the document as `pcb_design` and survives a save/load of the
  `.vkd`. New commands: `PCBRULES` (summary, `FILE <board>`, `NET <net>`,
  `PAD <designator>.<pad>`) and `PCBDRC` (width and clearance, resolved through
  the rules). Measured on the reference boards: 37 / 38 rules in 32 kinds, 15
  classes each — the four minimums agree with Altium's own `.RUL` export — and
  ZERO DRC violations, the closest pair exactly on the 4 mil rule. The DRC also
  found a reader bug it exposed: an Altium oval pad (shape 1 with two different
  sides) was drawn as a circle of radius max/2, adding up to 0.15 mm of copper
  that is not there; it is now drawn as the stadium it is.

- **Altium Designer boards (`.PcbDoc`) open natively, with their connectivity,
  and the board is cross-checked against the schematic.** A `.PcbDoc` is the
  same OLE2 container as a `.SchDoc`, but it keeps one STORAGE per record type
  and every storage owns a stream called `Data` — so the MS-CFB reader moved to
  `core/io/altium/Cfb.{h,cpp}` (shared, and now addressed by full stream PATH,
  which is the only unambiguous name in that file) and `core/io/PcbDocIo.{h,cpp}`
  reads nets, components, pads and copper objects (tracks, arcs, vias, fills,
  regions), walking every stream to its exact size and reporting any stream that
  does not land on its own length. Coordinates are int32 in 1/10 000 mil
  (component positions are text mil), y up; the copper extents of the reference
  board come out at 90,05 × 50,05 mm, the board size KiCad reads from the
  Edge.Cuts. The board opens as a viewing-grade 2D document on per-layer layers
  (`PCB_Cu_Top`, `PCB_Mech13`, …) with the electrical meaning on entity tags
  (`pcb.role`, `pcb.comp`, `pcb.pad`, `pcb.net`). Three new commands:
  `PCBINFO` (raw counters, or the open board), `NETLIST PCB [file]` (the board's
  nets as `designator.pad` sets) and `NETLIST CROSS <sch>` (concordance report:
  identical nets, RENAMED nets — same pads, other name, which is how Altium
  names board nets after their first pad — nets present on one side only, and
  nets whose pads differ, with the members in excess and missing). Verified
  against KiCad 9.0.8's `ALTIUM_DESIGNER` importer: every counter identical
  (32/33 nets, 49 components, 202 pads, 44 without net, 400 copper tracks, 113
  vias, 2 pours on PCBA1; 39/40, 36, 223, 65, 361, 278, 2 on PCBB1) and the
  per-net pad membership identical net for net. `.PcbDoc` is never written.

- **Altium Designer schematics (`.SchDoc`) open natively as 2D drawing
  (viewing-grade).** A `.SchDoc` is an OLE2 compound document whose
  `FileHeader` stream holds text property records, so the importer is a
  parser, not a reverse-engineering job: `core/io/SchDocIo.{h,cpp}` carries a
  self-contained CFB reader (header/DIFAT/FAT/mini-FAT/mini-stream, no new
  dependency), accepts both record framings found in the wild, and maps 20
  record kinds to core entities. Symbol primitives live IN the file, so no
  `.SchLib` is consulted. Coordinates are 1/100 inch (0.254 mm), origin
  bottom-left, y up; Delphi BGR colours are preserved per entity; fills
  become SOLID hatches; the drawing lands on five named layers (`Feuille`,
  `Composants`, `Fils`, `Ports`, `Etiquettes`). Wired into all three channels
  (CLI `open`, IPC `open`, File>Open, `dispatch:"schdoc"`). Electrical meaning
  rides in each entity's open JSON bag (`sch.role`, and for pins
  `sch.tipx`/`sch.tipy` — the electrical end is `LOCATION + direction ×
  PINLENGTH`, measured on the real sheets: 122/172 and 132/203 pin tips land
  on a connection point, zero land on `LOCATION`). No nets are built yet.
  Refusals by name: `.SchLib` libraries and non-CFB files. Approximations are
  reported: elliptical arcs and Béziers sampled, title-block text not drawn,
  images skipped. Tests: `test_schdoc.cpp` (5 cases, 76 assertions, goldens
  generated in memory covering both framings); real-sheet sections SKIP
  without `~/computer/sch-ref`.

- **File>Open takes several Gerber/Excellon files at once: one layer per file
  on the same drawing.** The kit pipeline already did this for a directory,
  but the Open dialog asked for a single path. `importGerberKit(doc,
  QStringList)` now runs that same pipeline over an arbitrary selection —
  possibly spanning directories (a directory in the selection expands, a file
  named twice still yields one layer, same-named roles get the usual `-2`
  suffix). A selection is a SET: a member that is not fab data or fails to
  parse is skipped with a warning (the import only fails when nothing at all
  could be imported), while an explicit SINGLE file keeps its hard error.
  File>Open uses `getOpenFileNames` and refuses a mixed selection BY NAME
  before touching the current document. Same contract on every channel:
  `open A.GTL B.GBL`, `import A.GTL B.GBL --save-as OUT.vkd`, IPC `open` with
  `"paths":[...]`, and a desktop "Open with" on a selection (`openPaths`);
  IPC error replies now carry the exact reason instead of a generic "could
  not open". Tests: `test_gerberkit.cpp` (7 sections) and
  `test_file_open.cpp` (2 sections); gui-smoke `gerber-multi:` phase.

- **Issue #12: a command that cancels itself while saying NOTHING is now an
  error in headless mode, and the tube the reporter needed is built natively
  by SWEEP.** The report was about the `manifold3d` Python wrapper taking
  `cylinder(height, radius_low, ...)` — a hand-written tube generator built
  100 mm discs instead of r=1.4 tubes. VikiCAD has no manifold3d dependency;
  the trap was upstream. But reproducing the need natively exposed a real
  VikiCAD trap of its own: `SWEEP 1 2` (profile and path on ONE line) fed
  both ids to the greedy `EntitySet` gulp, starved the path stage, and the
  command cancelled itself — the CLI answered `{"ok":true}` with an
  untouched document and zero messages, indistinguishable from success.
  `EXTRUDE 10 CUT 3` (target then profiles) had the same silence. Fix:
  `drive()` records where a command gave up (name + prompt) and
  `submit()` in STRICT mode turns an unexplained cancellation into a named
  error naming the cure (a `.vks` script, AGENT.md §2 rule 5). Two guards:
  the interactive GUI stays silent (an Escape IS the user's answer) and a
  command that already explained itself (LOFT names its refusal) is left
  untouched. Docs: AGENT.md §2 rule 5 + §7 gotchas — the manifold3d
  argument-order warning the issue asked for, AND the native answer:
  `CIRCLE` section + `LINE`/`ARC`/`PLINE` spine + a two-line `.vks` SWEEP
  builds the tube exactly (verified volume = pi·r²·L, 307.9 mm3 for
  r=1.4 × 50 mm; 773.8 mm3 across a curved 125.66 mm arc). Tests:
  `tests/test_silent_cancel.cpp` (6 cases, tag `[issue12]`, 29 assertions);
  gui-smoke `silent cancel:` + `tube:` phases.

- **Issue #9: a solid whose component name lives at the TOP level of its
  .vkd JSON (as scripts assembling documents by SQL write it) no longer
  loses it.** The canonical home is `geom.component` — what the STEP
  writer reads to name PRODUCT and what `DESCRIBE` shows. A script-built
  file with the name top-level only used to load an UNNAMED solid: the
  STEP export then stamped the XCAF auto-names (`SOLID`/`SHELL`/
  `COMPOUND`) instead of the real part names. Fix is a read-side
  fallback, not a writer change: `Entity::fromJson` gains a
  `postFromJson(obj)` second pass (virtual, no-op by default) and
  `SolidEntity` adopts the top-level `component` ONLY when
  `geom.component` came back empty — the canonical field wins when both
  levels carry a name, and the next save converges the file (the name
  migrates into `geom.component`). Real-world check on the 112-solid
  PSY1014 v4 document: before = 27 named PRODUCTs + 85 generic; after =
  112 PRODUCTs, 112 unique names, 0 generic. Tests:
  `tests/test_solid_component.cpp` (5 cases: load survival, canonical
  precedence, anonymity, .vkd round-trip with a SQL-style hot-patch,
  STEP PRODUCT naming). ctest 464/464.

- **Issue #11: the CLI `open` verb now dispatches by extension, exactly like
  the GUI's File>Open.** `$CLI open file.stl --save-as out.vkd` used to fail
  with `not a VikiCAD file (no entities table): file.stl` while
  `$CLI import file.stl --save-as out.vkd` and the GUI accepted the very same
  file — three copies of one policy, only two of them knowing the imported
  formats. `open` now goes through a single shared dispatch
  (`core/io/FileOpen.{h,cpp}`, `openFileAny()`): directory = Gerber kit,
  `.vkd` native, `.dxf`/`.dwg`, `.step`/`.stp`, `.igs`/`.iges`, `.stl`,
  EAGLE `.brd`/`.sch`/`.lbr`, a lone Gerber/Excellon file by content sniff,
  and the native store as the fallback so a renamed or extensionless `.vkd`
  keeps opening. Component tagging (file stem where STEP/IGES carried no part
  name, always for STL) is identical to File>Open. The `open` reply gains a
  `dispatch` field naming the arm taken AND mirrors the `import` verb's
  counters (`solids` `triangles` `imported` `skipped` `files` `entities`
  `layers` `warnings`), so the two verbs read alike. New guard: `open f.stl
  --save` is refused with `E_ARGS` (a bare `--save` would overwrite the
  SOURCE file with `.vkd` bytes) and the message names `--save-as`;
  `--save` on a natively-opened `.vkd` is unchanged. Docs: §1a/§1b rows now
  name the shared routing, plus a §7 gotcha explaining `open` vs `import`.
  Tests: `tests/test_file_open.cpp` (7 cases, tag `[issue11]`); gui-smoke
  `open dispatch:` phase. ctest 464/464.

- **Issue #10: `connect` reply wait window is tunable
  (`--timeout MS` / `VIKICAD_CONNECT_TIMEOUT`).** The CLI is a
  synchronous RPC client and the GUI answers only once the whole method
  finished — the fixed 10 s silence window made heavy `connect open`
  calls (>100 MB .vkd: 112 OCC solids took ~1-5 min) fail with a fake
  `E_TIMEOUT` while the load was progressing fine (the model WAS mounted
  — the client just gave up early). The window is now a per-call flag
  (`connect open big.vkd --timeout 900000`, positioned anywhere on the
  line) and an env var (`VIKICAD_CONNECT_TIMEOUT`, wins over the flag);
  bad values and unknown `--` options refuse with `E_ARGS`; the
  E_TIMEOUT message names both levers. The window is a silence budget
  re-armed by every reply chunk, so a large `query entities` flowing in
  chunks is never killed mid-transfer while a wedged GUI still aborts.
  Doc: AGENT.md §1c. gui-smoke: `cli timeout:` argument-handling phase.

- **Issue #8 — MESH2SOLID: signed volume normalised, and every shell of a
  concatenated mesh kept.** A mesh whose triangles wind INWARD sewed into
  a watertight solid whose volume came out NEGATIVE (measured −1000 mm³
  on a 10 mm cube, −353 on the reporter's tubes), so every downstream
  consumer saw anti-material. A concatenated union (two overlapping
  bodies sharing no vertex — the naive trimesh export) sewed into a
  COMPOUND of disjoint closed shells, which the single-shell code path
  reported as an "open shell" and never made a solid of. Both are fixed
  per shell: a closed shell becomes a solid, a solid measuring negative
  is reoriented outward (`BRepLib::OrientClosedSolid`, with an explicit
  shell reversal as a fallback), and everything — solids plus any
  genuinely open shell — is collected into one compound, nothing
  dropped. The MESH2SOLID report now gives the body count ("2 closed
  solids") instead of a bare "open shell", and names the flip when one
  happened. Measured: 28/28 real trimesh meshes of the SNC model set now
  convert to a positive volume — `tronc-cerebral.stl` was 19 104.76 mm³
  (14 of its 24 shells subtractive) and is 21 465.58 mm³ (its real
  material); `arachnoide` 2 579 743.52 → 2 579 782.83. 4 new regression
  test cases in tests/test_stl_import.cpp (inside-out cube, two disjoint
  shells, mixed winding, message wording).

- **Issues #1-#4 from the headless drawing agent (SNC session).** One
  batch, four fixes: (1) the one-invocation-one-document CLI contract is
  spelled out (AGENT.md §1a) and `SKETCH CLOSE` with no sketch now
  explains the fresh-document cause instead of a bare "no sketch is
  open"; (2) the empty-gulp EntitySet refusal names the command still
  waiting and its prompt ("expected entity ids for command EXTRUDE
  (waiting at \"Select profiles:\")..."), `--exec` accepts `;`-separated
  complete commands, and E_EXEC messages carry the failing segment; (3)
  new `SETCOLOR <ids> <#RRGGBB|name> [alpha]` command (hex or basic
  names, alpha = percent transparent, pickfirst, one-transaction undo)
  feeding the existing per-entity colour/transparency path — .vkd,
  viewer and STEP STYLED_ITEM/COLOUR_RGB all honoured (AGENT.md §2b,
  tests/test_setcolor.cpp); (4) STL import returns a `warnings` array
  (CLI JSON + GUI history) telling the caller a mesh cannot cross STEP
  (empty MANIFOLD_SURFACE_SHAPE_REPRESENTATION) and naming MESH2SOLID
  as the cure — no implicit conversion, the explicit choice stays the
  rule. ctest 448/448; gui-smoke 333/334 (the single failure is a stale
  GUI holding the IPC socket, not the code).

- **Sculpted avatar build, studio lighting, hands (aesthetic worksite).**
  The rigid manikin gains a `build: "sculpted"` mode (schema-v1-tolerated
  extension fields, proposed for v2): limbs are single revolved fusiform
  solids closed by hemisphere caps (tapering to the child joint's radius
  so bent knees/elbows stay continuous at any angle), the torso is an
  elliptic loft (smoothed cubic profile, dense ruled sections — shoulders
  melt into deltoid caps, marked waist, sculpted pelvis blob on the
  root), knuckle spheres bridge every articulation, and per-joint
  taper/flatten maps shape feet and hands. The offscreen renderer moves
  to per-pixel shading with a camera-relative three-point light rig,
  material derived from the avatar's roughness/metallic, and an optional
  translucent contact shadow anchored under the animation's supports
  (`presentation.ground_shadow`). A new `humanoid-14` chain adds ~9 cm
  wrist-articulated mitten hands; its `accepts_pose_chains` extension
  lets the existing humanoid-12 pose bank render unchanged with hands at
  rest (explicit warning, surfaced in the CLI JSON and the `anim load`
  IPC reply). Contract CLI unchanged; byte determinism kept; ~2.4 s per
  240-frame pose; heaviest GLB 1.24 MB. Three selectable avatar variants
  shipped to GenMov3D with a 4x5 comparison sheet; the sage `sculpte`
  variant won a three-lens judge panel, and an adversarial review
  (6 finders + refuters) confirmed 6 defects, all fixed (bounded torso
  loft on short generic joints, direction-agnostic deltoids, strict
  extension parsing with no silent fallbacks, edit-chain re-export).
- **Timeline dock (GUI half of the animation module).** Load a pose3d +
  avatar (avatar selector from the sibling directory), play/scrub the
  clip on the 3D view through a new non-pickable animation overlay posed
  per frame via `SetLocalTransformation` (never a scene rebuild —
  scrubbing back to a frame is pixel-EXACT), clickable keyframe markers,
  light editing (shift a keyframe's time, adjust one joint's channels)
  and pose3d re-export. Fully agent-drivable over IPC (`connect anim
  load|frame|play|stop|clear|status`); gui-smoke gained a timeline phase
  (334 checks green).
- **Animation module: generic kinematic chains, animated GLB, looping
  WebP (`vikicad-cli anim render`).** New `core/anim/`: typed joints
  (ball/revolute/prismatic/fixed/free), sparse keyframes densified with
  carry-forward, quaternion slerp, forward kinematics, per-channel joint
  stops that warn without clamping. Avatars dress a chain through the
  `AvatarProvider` seam (rigid = fused OCCT capsules + ellipsoid head; a
  skinned provider can plug in later). Exports an animated binary glTF
  (hand-rolled writer, validated in tests by an independent vendored
  reader, cgltf 1.15) and an animated transparent WebP (libwebpmux,
  streaming encoder), both byte-deterministic. Offscreen rendering lives
  in a new `vikioffscreen` lib (virtual window + RGBA dump, background at
  alpha 0) so visualization stays out of vikicore. Proven on the 15 real
  GenMov3D pilot poses: 15/15 render, 240 frames each in ~4.5 s, zero
  warnings, WebP 0.4-1.2 MB per loop.
- **Aperture macros with variables and arithmetic (RS-274X).** `%AM` bodies
  using `$n` variables, assignments and expressions (`+ - x /`, parentheses,
  unary minus) now parse: the macro is bound at `%ADD` time into a private,
  fully numeric copy, so rings, the inspector, camMeta and the RS-274X
  writer never see a variable. This is what P-CAD/Protel kits (the classic
  `OC8` octagon) are made of. Two more old-writer archaisms accepted with a
  warning instead of a refusal: `D01` before any `G01/G02/G03` (linear has
  been the de-facto default since RS-274D) and parameters passed to a
  variable-free macro. Protel short extensions (`.top/.bot`, `.smt/.smb`,
  `.sst/.ssb`, `.spt/.spb`) get their proper kit roles. A 7-file P-CAD kit
  that previously imported 1 file now imports 7 (39 130 entities).
- **IGES import (.igs/.iges).** Same XCAF pipeline as STEP
  (`IGESCAFControl_Reader`), so colours and names survive where the file
  carries them. IGES models are usually trimmed surfaces, not solids — a
  solid-free file imports as ONE viewable entity instead of failing.
  Import only; VikiCAD does not write IGES.
- **EAGLE libraries (.lbr) open as a contact sheet.** Every package and
  symbol becomes one cell of a grid, its name printed underneath on a
  dedicated "Labels" layer; `>NAME`/`>VALUE` stay literal exactly like
  EAGLE's own library editor. Proven against all 73 XML libraries in the
  vault (up to 495 679 entities) with zero skipped nodes.
- **EAGLE 6+ import (.brd/.sch), viewing-grade.** File ▸ Open, File ▸ Import
  EAGLE, the IPC `open` verb and `vikicad-cli import` all read EAGLE XML
  boards and schematics natively (QXmlStreamReader, no new dependency).
  Boards are flattened: packages at their element positions (bottom-side
  elements mirror AND swap to the b-layers), copper tracks become polylines
  with their real widths and round caps, pads/vias solid annuli pierced by
  their drill, pours their honest outline (EAGLE never stores the computed
  fill). Schematics resolve part → deviceset → gate → symbol, substitute
  `>NAME`/`>VALUE` (smashed attributes included), draw pins with names,
  nets with junction dots and net-name labels, and lay multiple sheets side
  by side. EAGLE layers become document layers with EAGLE's own names,
  16-colour palette, visibility and a paint order that stacks like EAGLE
  (bottom copper first, annotations last). EAGLE dimensions map to live
  DimensionEntity/LeaderEntity. Proven against the whole vault: 145/145
  real files (67 boards, 78 schematics up to 5 sheets) import with ZERO
  skipped nodes. Deliberate refusals name the cure: v5-and-older binaries
  ("open in EAGLE 6+ and save"), .lbr libraries, and non-EAGLE `.sch` files
  from other tools. Closing the window, New, Open and the imports
  now ask Save / Discard / Cancel when the drawing has unsaved changes, and
  the title bar marks the state with the classic `*`. Tracking is an id
  comparison on the undo journal (each committed transaction gets a
  lifetime-unique state id), so undoing back to the last saved state clears
  the flag, and a state abandoned on a dead redo branch can never pass for
  saved. Imported documents (DXF/DWG/STEP/STL/Gerber kits) start life
  modified — they exist nowhere as a `.vkd` yet. Headless flows are
  untouched: the IPC `open`/`save` verbs never prompt.
- **DWG export.** `File ▸ Export ▸ DWG`, the Save As dialog, the IPC
  `export` verb and `vikicad-cli export FILE.vkd OUT.dwg` all write DWG
  r2000 through GNU LibreDWG's `dxf2dwg` (PATH or `~/.local/bin`, the same
  lookup as the import fallback). The intermediate DXF is made canonical
  first — two vendored libdxfrw patches: `0005` gives every entity its
  owner handle (330) and drops the empty CLASSES section (without owners,
  LibreDWG stored the entities as orphans and every reader saw an EMPTY
  drawing), `0006` writes the MTEXT rotation as the X-axis direction
  vector 11/21/31 (group 50 is fatal to LibreDWG, and readers guessing
  its unit no longer have to). Proven at scale: a 5 186-entity imported
  drawing exports and reads back 5 186/5 186 with all types intact,
  block-embedded hatches included. Conversion runs in a temp dir and the
  target is only written on success.
- **Save As speaks every format.** The Save dialog now offers VKD, STEP,
  DXF, DWG, STL and OBJ. Picking a non-native format EXPORTS (same engine
  as File ▸ Export) and leaves the open document untouched — path, title
  and dirty flag stay on the `.vkd`; a lossy format never silently becomes
  the working file. With no typed suffix, the selected filter decides.
- **Clipboard: Ctrl+C/X/V, including across documents.** New `COPYCLIP`,
  `CUTCLIP` and `PASTECLIP` commands (Edit menu, standard shortcuts) put a
  self-contained JSON payload on the system clipboard under the
  `application/x-vikicad-entities` MIME type: entities travel with the
  layers, block definitions and dimension styles they reference — and
  solids with their BREP — so pasting works in the same document, in
  another document, or in another running VikiCAD. Layers are matched by
  name (created when missing; an existing layer of the same name wins).
  Paste asks for an insertion point with a live ghost (2D and 3D); Enter
  pastes at the original coordinates, the cross-document alignment case.
  The pasted set becomes the selection. Typing in the command bar still
  copies/pastes text — focused text fields keep the standard keys.
- **STL import**: `.stl` files open as a mesh — one OCCT face carrying the
  triangulation, so viewing, measuring, sectioning and placing
  (`MOVE3D`/`ROTATE3D`, insert-as-component) all work. Both dialects are
  detected by content, which matters because a binary STL's 80-byte header
  often begins with the word `solid`. Booleans and fillets need real
  geometry and refuse with a message saying so; `MESH2SOLID` (alias `M2S`)
  sews the triangles into a BREP solid on demand, capped at 20 000
  triangles (`VIKICAD_MESH2SOLID_MAX` overrides) because the cost is
  dominated by memory — 52 k triangles measured at 39 s and 817 MB.
- **STEP colour, transparency and part names**, both directions. Import
  now goes through `STEPCAFControl_Reader`/XCAF and looks colour up per
  SOLID (real exporters style each body, not the part), export through
  `STEPCAFControl_Writer`. A ByLayer solid is deliberately left unstyled.
  New `colored`/`named` counts report what the FILE carried, so "no
  colour" is never mistaken for "colour lost".
- **OBJ export writes materials**: a `.mtl` beside the `.obj`, one material
  per colour+transparency pair, plus `o <component>` names. A model with no
  explicit colour gets no `.mtl` and no `mtllib` line.
- Fixed: OCCT printed parse diagnostics on **stdout**, which corrupted the
  CLI's JSON reply on a malformed STL. Silencing is now shared by every
  importer (`core/io/OcctMessages.h`).

## 0.2.0 — 2026-07-17

Fusion-style 3D interaction, full headless/agent parity, and a new PCB
fabrication (Gerber/Excellon) editor.

- **3D interaction**: the 3D view is an input device — hovering a face sets
  the work plane and drives the ghost preview (red = material removed, blue
  = added); box-select drag, right-drag orbit / short right-click = a
  tree-structured context menu (Hole ▸/Face ▸/Edges ▸/Move ▸/Select ▸);
  Alt+click / "Select ▸" opens a candidate resolver that highlights each
  option, including an X-ray ghost that glows *through* occluding solids;
  ViewCube; SPLIT/COMBINE solids by a plane or curved face; a parametric
  `FeatureTree` (hole/shell/extrude…) editable from the Properties panel.
- **Sketches v1**: lightweight, named, drawn on any face or work plane,
  visible in the 3D view, with no dependency from an already-generated
  solid back onto its source sketch (editing a used-up sketch never
  regenerates the part).
- **Multi-STEP assemblies**: `ASSEMBLY` command, assembly tree panel,
  per-solid color/transparency, and multi-file selection when inserting STEP
  components.
- **Agent parity**: every mouse action has a headless equivalent —
  index-addressed `INSPECT`/`FEATEDIT`/`PUSHPULL`/`SHELLOPEN`/`SPLITFACE`/
  `FILLETEDGES`/`CHAMFEREDGES`/`MATE`/`DRAFT`, `DESCRIBE` + `query --describe`
  (computed volume/area/bbox/centroid/features, no BREP blob), IPC `viewdir`
  for a view→screenshot→diff loop. The complete guide,
  **[docs/AGENT.md](docs/AGENT.md)**, was validated end-to-end by an agent
  given nothing but the guide itself.
- **PCB fabrication editor (new)**: read, inspect, measure, edit and
  re-export **Gerber RS-274X and Excellon** files — without a full EDA suite.
  Open a whole fab-output kit (directory or single file, GUI/CLI/IPC) with
  one layer per file, correct negative (LPC) polarity rendering, a CAM-style
  layer stack (per-layer transparency/paint order/role, mirrored bottom
  view), edge-to-edge clearance measurement (`MINDIST`), an aperture
  inspector, drill reports, and an RS-274X/Excellon writer whose output was
  checked pixel-for-pixel against `gerbv` (the reference renderer) on real
  fabrication kits. `PANELIZE`, and a DXF↔Gerber bridge (draw a board
  outline in 2D, export it as a clean `.GKO`). See
  **[docs/PCB_CAM.md](docs/PCB_CAM.md)**.
- File > Export (STEP/DXF/STL/OBJ/Gerber kit) and the matching IPC `export`
  verb.
- Hardening: previously-dead Ctrl+Z/Ctrl+Y (ambiguous Qt shortcuts), booleans
  that silently produced zero solids, leaked-transaction undo corruption —
  all fixed at the root with regression tests.
- Test suite: 1506 → **5142 assertions across 334 cases**; the live-GUI
  regression harness (`scripts/gui-smoke.sh`): 0 → **224 checks**, including
  an automated visual diff of Gerber output against `gerbv`.

## 0.1.0 — 2026-07-09

First public release.

- **2D drafting**: LINE/CIRCLE/ARC/RECT/PLINE/ELLIPSE/SPLINE/POINT/XLINE;
  MOVE/COPY/ROTATE/MIRROR/SCALE/STRETCH; TRIM/EXTEND/OFFSET/FILLET/CHAMFER/
  BREAK/JOIN/EXPLODE; object snaps, ORTHO/POLAR/GRID, vertex grips, layers,
  mm/inch toggle.
- **Annotation**: MTEXT, five dimension types regenerated live from DimStyle,
  leaders, hatches, MATCHPROP.
- **Organization**: blocks with attributes, associative rect/polar arrays,
  sticky notes (markdown, pinnable to entities), layouts with exact-scale PDF
  plotting.
- **Interop**: DXF R12–2018 import/export (vendored libdxfrw), DWG import via
  external `dwg2dxf`, STEP round-trip with sidecar notes.
- **3D solids**: work planes, EXTRUDE/REVOLVE from closed 2D profiles,
  UNION/SUBTRACT/INTERSECT, FILLET3D/CHAMFER3D, push/pull on faces, shaded
  OCCT view with interactive 3D selection, parametric feature tree.
- **Assembly**: multi-STEP component tree with per-solid color/transparency.
- **Export**: STL/OBJ mesh export, PDF plots, DXF, STEP.
- **Automation**: headless `vikicad-cli` with single-line JSON output, `.vks`
  command scripts (AutoCAD `.scr` semantics), JSON-RPC IPC socket on the
  running GUI (`vikicad-cli connect`).
- Native SQLite `.vkd` file format with full undo journal.
