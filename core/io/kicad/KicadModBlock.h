#pragma once

#include <QString>
#include <QStringList>

#include "doc/Block.h"
#include "io/kicad/KicadModIo.h"

// THE BRIDGE: a footprint READ from a `.kicad_mod` becomes a footprint BLOCK —
// the one geometry model this repository has (pcb/FootprintLib.h). The exact
// twin of io/altium/PcbLibBlock.h for the other gateway, and deliberately so: a
// KiCad pad and an Altium pad must become the SAME entities, or the pour, the DRC
// and the Gerber export would have two kinds of copper.
//
//   pad     closed zero-width polyline (or a circle) through pcb::padGeometry,
//           i.e. the SAME outline the board's pads have, on the layer the file
//           states, tagged `pcb.role="pad"` + `pcb.pad` + `pcb.layer`;
//   line    two-vertex polyline, `pcb.role="track"`;
//   arc     sixteen-segment polyline — the reader's declared approximation
//           (io/PcbDocIo.cpp `addArc`), `pcb.role="arc"`;
//   circle  a closed polyline of 32 samples, `pcb.role="arc"` (a full circle is
//           what the Altium reader states as an arc of 0..360);
//   rect    closed four-vertex polyline: `pcb.role="fill"` when the file says it
//           is filled, `pcb.role="track"` when it is an outline;
//   poly    closed polyline: `pcb.role="region"` when filled, `pcb.role="track"`
//           when it is an outline;
//   text    TextEntity at its own height and rotation, `pcb.role="text"`.
//
// Every entity also carries `pcb.kicad_layer` (the KiCad layer NAME) when it came
// from a `.kicad_mod`, so the writer can put it back on the layer it was on —
// including a layer the document has no code for (code 0), which would otherwise
// have to be guessed onto a mechanical layer. A text carries `pcb.kicad_text`
// ("reference" | "value" | "user") for the same reason.
//
// WHAT THE DOCUMENT CANNOT HOLD, and how it is named:
//   * a ROUND-RECT pad: the document knows four shapes (Circle, Rect, Octagon,
//     Oval). A round rect whose corner radius is half the short side IS a
//     stadium, and is carried exactly as Oval; any other radius is carried as a
//     rectangle with a note stating the radius that was squared — the same rule
//     io/PcbDocIo.cpp applies to Altium's rounded pads, not a new invention;
//   * a TRAPEZOID pad: nothing in the document holds it — REFUSED by name;
//   * a DRILL: the document states a pad's OUTLINE, not its hole — the outline
//     is carried and the hole is named (the Altium bridge says the same);
//   * a 3D model: KiCad states a reference + placement, never geometry — named,
//     not lost (card LIB-5 owns the native 3D field).
namespace viki {

struct KicadModBlockResult {
    bool ok = false;
    QString error;
    QStringList notes;   // what could not be carried, named (drills, models, ratios)
    int pads = 0;
    int strokes = 0;     // lines + arcs + circles + rects + polys
    int texts = 0;
    int squarishPads = 0; // round-rect pads carried as rectangles
};

// Fills `block` (its entities and its metadata) from `fp`. The block is CLEARED
// first: this builds a definition, it does not merge into one.
KicadModBlockResult buildKicadModBlock(const KicadModFootprint& fp, BlockDef& block);

} // namespace viki
