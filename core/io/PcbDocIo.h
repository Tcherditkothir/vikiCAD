#pragma once

#include <memory>

#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// Altium Designer PCB (.PcbDoc) reader — "S5, connectivity-bearing".
//
// Container: MS-CFB (see io/altium/Cfb.h — the streams are addressed by full
// path, "Nets6/Data", because a .PcbDoc repeats the name "Data" in every
// storage).
//
// Frame (measured on the two reference S5M0 boards, and cross-read against
// KiCad 9.0.8's independent ALTIUM_DESIGNER importer, which is the third-party
// judge for this file):
//
//   Nets6, Components6, Polygons6   u32 length + ASCII "|KEY=VALUE|..." record
//   Classes6                       the same frame as Nets6: u32 length + record
//   Rules6                         a u16 RECORD TAG, then u32 length, then the
//                                  record (the tag is NOT the length's high
//                                  half: reading Rules6 as u32-length makes the
//                                  first read 0x0000014AE, i.e. 84 654 798 bytes,
//                                  and the stream looks corrupt)
//   Pads6                           u8 record type 2, then six length-prefixed
//                                   sub-records (1 = pad designator,
//                                   5 = size & shape, 6 = per-layer sizes)
//   Tracks6 Arcs6 Vias6 Fills6      u8 record type, then one length-prefixed
//   Texts6                          sub-record (11 = region); Texts6 is type 5
//                                   with TWO sub-records (object, then string)
//   Regions6                        sub-record (11 = region)
//   Header / Data                   "Header" of every storage is the record
//                                   count, "Data" the records themselves.
//
// Every stream is walked to its exact end; a stream that does not land on its
// own size is a framing bug and is reported as such, never read past.
//
// Units: coordinates are int32 in 1/10 000 mil (region outlines are the same
// unit in doubles). Proof: the track extents of S5M0PCBA1 are
// x [3346.46, 6891.73] mil = 90.05 mm wide, y [393.70, 2362.20] mil = 50.05 mm
// tall — exactly the board size KiCad reports from the Edge.Cuts outline.
// Component X/Y are text ("5657.4803mil") and are parsed as lengths.
// Altium's y axis grows upwards, and so does vikiCAD's document space, so no
// flip is applied (same choice as the .SchDoc importer).
//
// Connectivity model: the file already KNOWS which net every pad and every
// copper object belongs to (net index in Nets6), so nothing is inferred from
// geometry. `pcb::Connectivity` (core/pcb/Connectivity.h) rebuilds the nets on
// demand from the `pcb.*` tags written here, the same way the schematic netlist
// is rebuilt from the `sch.*` tags — no cached state in the document.
//
// Entity tags written by this importer:
//   pad     pcb.role="pad"      pcb.comp=<designator> pcb.pad=<pad designator>
//           pcb.drill=<mm> when the record states a hole (LIB-12; absent = SMD)
//   via     pcb.role="via"      pcb.via_layers=<start>-<end> pcb.drill=<mm>
//           (LIB-12: Pads6 sub-record 5 +45 and Vias6 +25, the offsets the block
//           above `Reader::pads` measures and the kit's own .DRR confirms)
//   copper  pcb.role="track" | "arc" | "via" | "fill" | "region"
//   text    pcb.role="designator" | "comment" | "text"  pcb.text=<the same word>
//           pcb.comp=<designator, when the record names a component>
//           pcb.mirrored=true on a bottom-overlay text the file mirrors
// Every one of them carries pcb.net=<net name> (empty = the file's "no net"
// code 0xFFFF) and pcb.layer=<Altium layer number>.
//
// Silkscreen text (Texts6) is read whole — designators, comments and free
// texts — at the record's own position, height, rotation and layer. The
// earlier reader drew only the designators, and drew each of them at its
// component's origin, 1.5 mm high, unrotated, on layer 33: on S5M0PCBA1 that
// displaced 49 of 49 drawn texts by 4.7 mm on average (15.3 mm worst) and put
// the 8 bottom-overlay texts on the top overlay. Measured against the plotted
// .GTO/.GBO, the records' own anchors are right to 0.00 mm (median).
//
// Arc angles are DEGREES in this format, and a record whose end equals its
// start (0 .. 360) is a full circle: the plotter draws it as a complete round
// outline. All 23 arcs of S5M0PCBA1 are of that kind.
//
// Limitations, each declared in warnings rather than silently dropped: arcs are
// drawn as polylines (16 segments), pad rotation is applied to the top-layer
// shape only, a mirrored text keeps its position,
// rotation and height but the mirroring itself is not represented (TextEntity has
// no mirror flag), and the board OUTLINE stream (Board6) is not read — the copper
// pours in Regions6 already delimit the board. (Pads' and vias' DRILL used to be
// on this list; LIB-12 ports it — as a round diameter, which is what both
// reference boards state.)
//
// PADS6 PER-LAYER SIZES (M9, io/PcbDocPadStack.h). The sub-record 6 table IS read
// and IS applied since M9: a pad whose record states another copper size on a
// layer carries that table on the entity (`pcb.padstack`), the DRC measures the
// layer's copper, and a pad whose table repeats the drawn size carries nothing —
// which is every pad of both reference boards, measured (0 of 202 of
// S5M0PCBA1, 0 of 223 of S5M0PCBB1), and the reason their digests did not move.
// The per-layer SHAPE table (inner_shape[29], alt_shape[32]) is read and COUNTED
// but not applied: the model carries dimensions, and the count of pads that
// differ in shape is reported so the gap is visible.
//
// Pad shapes (sub-record 5 byte 49): 2 = rect, 3 = octagon, 1 = circle when both
// sides are equal and an OVAL (a stadium — a capsule) when they are not. The
// oval matters: drawn as a circle of radius max/2 it bulges by (max-min)/2 on
// the short axis, which on S5M0PCBA1 is 0.15 mm of copper that is not there, i.e.
// six times that board's 4 mil clearance rule. Any other shape code is drawn as
// a rectangle.
namespace viki {

struct PcbDocStats {
    int nets = 0;           // named nets in Nets6 (the "no net" code 0xFFFF is not one)
    int components = 0;     // Components6 records
    int pads = 0;
    int padsWithoutNet = 0; // net code 0xFFFF
    // LIB-12 — THE DRILL, ported into the model. `padsWithDrill` counts the pads
    // whose Pads6 sub-record 5 states a hole (+45, mm) — S5M0PCBA1 69 of 202,
    // S5M0PCBB1 52 of 223; the others are the surface-mount pads and state 0.
    // `viasWithDrill` counts the vias whose Vias6 record states one (+25) — 113 of
    // 113 and 278 of 278. The diameter goes on the entity as `pcb.drill` (mm), the
    // key PCB3D's copper already cuts with, so the volume it reports stops being
    // an upper bound. The counts match each kit's own NC-drill report (`.DRR`),
    // tool by tool — see the block above `Reader::pads` in io/PcbDocIo.cpp.
    int padsWithDrill = 0;
    int viasWithDrill = 0;
    // M9 — the per-layer table (Pads6 sub-record 6, see io/PcbDocPadStack.h).
    // `padInnerTables` counts the records that carried the 29-layer table at all
    // (52 on S5M0PCBA1), `padStacks` those whose table said something the drawn
    // size does not (0 on both reference boards — measured, and the reason their
    // digests do not move). `padShapeDiffs` counts pads whose per-layer SHAPE
    // differs: read, counted, NOT applied (this model carries dimensions).
    int padInnerTables = 0;
    int padStacks = 0;
    int padShapeDiffs = 0;
    int padStacksUnreadable = 0;
    // PCB-IMPORT-PASTE (t_20b36d33) — the mask openings a pad CARRIES. Altium
    // derives both the paste opening and the solder-mask opening from the pad's
    // own size plus the board's mask rule (Rules6). The reader RESOLVES the
    // expansion and writes it on the pad (`pcb.mask.paste` / `pcb.mask.solder`,
    // mm or "none"); the Gerber writer builds the opening as a projection of the
    // pads, exactly as it projects a through pad's copper onto every copper layer
    // — derived geometry is not copied into the document, so it cannot go stale.
    // `pasteOpenings` / `solderOpenings` count the PADS that carry an opening of
    // that family (S5M0PCBA1: 132 = 114 top + 18 bottom, and 202 = 115 + 18 + 69
    // through pads); the CAM projection's own per-layer counts are the four the
    // kit's .GTP/.GBP/.GTS/.GBS Gerbers carry (114 / 18 / 184 / 87);
    // `maskOpeningsDropped` is the pads
    // whose MANUAL expansion cancels the opening (S5M0PCBA1 has one, at
    // -3.9999996 mm, which is why its .GTP has 114 flashes for 115 top-side pads)
    // and `maskRuleMisses` the pads whose mode is "rule" on a board that states
    // no rule of that kind (expansion then taken as 0, said out loud).
    int pasteOpenings = 0;
    int solderOpenings = 0;
    int maskOpeningsDropped = 0;
    int maskRuleMisses = 0;
    int tracks = 0;
    int arcs = 0;
    int vias = 0;
    int fills = 0;
    int regions = 0;
    int polygons = 0;
    // A4 — the outlines read out of Polygons6. `polygonContours` counts the
    // records whose outline could be carried as a closed ring (straight
    // segments only); `polygonArcs` the records that could not, because the
    // ring carries no arc (said by name in the warnings, never silently
    // dropped). `polygonsFiled` counts the polygons whose Regions6 fill is now
    // filed under a zone name (pcb.zone), so the pours it owns are named.
    int polygonContours = 0;
    int polygonArcs = 0;
    int polygonsFiled = 0;
    int copperObjects = 0;  // tracks+arcs+vias+fills+regions that carry a net
    int tracksWithNet = 0;
    int arcsWithNet = 0;
    int viasWithNet = 0;
    int fillsWithNet = 0;
    int regionsWithNet = 0;
    int drawings = 0;      // net-less tracks+arcs: mechanical/overlay artwork
    int texts = 0;         // Texts6 records drawn (designators, comments, free)
    int textsMirrored = 0; // of which carry the file's mirror flag (bottom overlay)
    int entities = 0;      // entities added to the document
    int skipped = 0;       // records of a kind this reader does not draw
    // Classes6 / Rules6 — the design model (S6). Both are counted here and
    // carried whole in the import result; see pcb/NetClass.h and
    // pcb/DesignRules.h for what each record means.
    int classes = 0;          // Classes6 records
    int netClasses = 0;       // KIND=0
    int superClasses = 0;     // SUPERCLASS=TRUE
    int autoClasses = 0;      // AUTOGENERATEDCLASS=TRUE
    int rules = 0;            // Rules6 records
    QStringList ruleKinds;    // "Clearance 1", "Width 1", ... in first-seen order
    // LIB-8 — Board6: the board's OWN contour and layer stack, the two facts a
    // 3D substrate is built from. `boardOutlineVertices` counts the ring as it
    // will be extruded (arcs already flattened, closing point dropped);
    // `boardOutlineArcs` how many of its corners were arcs. `boardThicknessMm`
    // is the sum of the physical heights the stack states (0 = none stated).
    int boardOutlineVertices = 0;
    int boardOutlineArcs = 0;
    int boardStackLayers = 0;
    double boardThicknessMm = 0.0;
    QStringList layers;
    // Copper extents in mm (netted copper objects and pads only).
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
};

struct PcbDocImportResult {
    bool ok = false;
    QString error;
    PcbDocStats stats;
    QStringList warnings;
    // The board's design model, read from the file and also attached to the
    // document (meta key "pcb_design", so a saved .vkd keeps it).
    pcb::NetClassSet classSet;
    pcb::DesignRuleSet ruleSet;
    // The same rules as ONE named, applied rule set — `altium-import`
    // (pcb/RuleSets.h). This is what RULESET lists, exports and re-imports, and
    // what PCBDRC resolves through; `ruleSet` above stays for the S6 callers.
    pcb::RuleLibrary ruleLibrary;
    std::unique_ptr<Document> document;

    // Path this board was read from — the cross-check report names it.
    QString path;
};

// True when the file is an OLE2 compound document carrying the Altium PCB
// header ("PCB 6.0 Binary File" / UTF-16 "PCB 5.0 ...") and the PcbDoc streams.
// A .SchDoc (also OLE2) is refused here, and so is a .PcbLib.
bool looksLikePcbDoc(const QString& path);

// Reads the board: nets, components, pads, copper objects, plus a viewing-grade
// 2D document (pads, tracks, arcs, vias, fills, region outlines and holes) with
// the connectivity tags described above. Never writes anything.
PcbDocImportResult importPcbDoc(const QString& path);

} // namespace viki
