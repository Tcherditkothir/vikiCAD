#pragma once

#include <memory>
#include <vector>

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "geom/Vec2d.h"
#include "pcb/Footprint3d.h" // FootprintModelBox (OCCT-free box)

// THE BOARD IN 3D, LEVEL 2 — THE COPPER (card LIB-11).
//
// LIB-8 extruded the substrate and placed the component bodies; the copper was
// named out of scope. This file extrudes it: tracks and arcs (the drawn width
// swept round, as the CAM draws them), pads (their real outline, the per-layer
// table honoured), vias (their barrel across the span `pcb.via_layers` states),
// fills, and pours (`region` islands, with their `region_hole` cut-outs
// SUBTRACTED from the island that contains them).
//
// WHERE THE COPPER SITS (decided here, and written in docs/AGENT.md § LIB-11):
//
//   * The substrate occupies z in [-t, 0], z = 0 being the TOP face (LIB-8).
//   * The top copper is a FILM POSED ON that face: z in [0, +t_cu]. The bottom
//     copper is the mirror film under the board: z in [-t - t_cu, -t]. An inner
//     layer is placed where the board's own STACK puts it, inside the substrate,
//     and the report names it as buried (an inner layer is not visible from
//     outside).
//     Why posed and not buried: the .vkd carries the board as ONE thickness (the
//     whole stack, mask included) and states no copper/mask interface, so copper
//     buried in the substrate would be invisible in the view — which is the whole
//     point of the layer. Posing the films is what the existing 3D viewers do;
//     the thickness is the stack's own 1.4 mil, not invented. The component
//     bodies are NOT moved: LIB-8 places a top body on z = 0, so it now stands on
//     the film, and the report says so once.
//   * t_cu comes from the stack (`V9_STACK_LAYER<n>_COPTHICK`, read by
//     io/altium/Board6Io.cpp): the first copper layer for the top film, the last
//     for the bottom one. A board that states no copper layer falls back to
//     0.035 mm BY NAME.
//   * A THROUGH pad (code 74, or a per-layer table naming several copper layers)
//     and every via span the whole thickness: one solid from the top film's outer
//     face to the bottom film's. THE DRILL IS PORTED (card LIB-12): the reader
//     writes `pcb.drill` (mm) on the pads and vias whose record states a hole —
//     182 of them on S5M0PCBA1, which is its own .DRR report's "Totals 182" — and
//     it is CUT, twice over: the barrel loses a cylinder through the whole span,
//     and each layer's FILM loses the disc, so the per-layer area and volume are
//     the copper that is really there. An object that states no `pcb.drill` is
//     extruded SOLID, and that is named once with its count (a via the file gives
//     no hole is a solid barrel).
//
// IT IS A VIEW, NOT A MUTATION, like LIB-8: the solids go into the throwaway
// document the caller owns, and the document digest does not move.
namespace viki {

class Document;

namespace pcb {

// One copper layer, where it sits in z, and why.
struct CopperLayerFrame {
    int layer = 0;      // Altium code: 1 = top, 2..31 = mid, 32 = bottom
    QString token;      // "TOP" | "MID2" | "BOTTOM" — the STEP/component name
    double zMin = 0.0;
    double zMax = 0.0;
    double thicknessMm = 0.0;
    bool posed = false;      // true = a film on a face of the substrate
    bool placeable = true;   // false = the stack does not say where it goes
    QString placement;       // the sentence the report prints
};

// The z-frame of every copper layer the board uses, from its own stack.
struct CopperStack {
    bool ok = false;
    QString error;
    double substrateZMin = 0.0;
    double substrateZMax = 0.0;
    double topThicknessMm = 0.0;
    double bottomThicknessMm = 0.0;
    QString thicknessSource;      // where t_cu came from, in words
    double defaultThicknessMm = 0.035;
    std::vector<CopperLayerFrame> layers; // ascending Altium code
    QStringList notes;                    // named decisions, never silent
};

// Builds the z-frame. `substrateThicknessMm` is the board's whole thickness
// (LIB-8, from the same stack) and `namedLayers` the copper codes the board's
// objects use. The copper layer COUNT comes from the stack, so a board whose
// every pad is drawn on the multi-layer code 74 still gets both of its layers.
CopperStack copperStackOf(const QJsonObject& board, double substrateThicknessMm,
                          const std::vector<int>& namedLayers);

// One (layer, role) row: what the composition did with that family.
struct CopperFamilyRow {
    int layer = 0;
    QString role;      // track | arc | pad | via | fill | region
    int objects = 0;   // objects of that family on that layer
    int solids = 0;
    double grossVolumeMm3 = 0.0; // their films' volumes — overlaps COUNTED
    FootprintModelBox box;
};

struct CopperLayerReport {
    CopperLayerFrame frame;
    int objects = 0;
    int extruded = 0;
    int refused = 0;
    int tracks = 0, arcs = 0, pads = 0, vias = 0, fills = 0, regions = 0;
    int throughPads = 0;    // pads whose copper spans several layers
    int cutOuts = 0;        // region_hole rings subtracted from their island here
    // LIB-12: the drill. `drilled` counts the objects on this layer whose stated
    // hole was CUT (from their film and from their barrel), and `drillAreaMm2` the
    // disc area they state ON THIS LAYER (pi r^2 each). What the layer's union
    // actually lost can be less: a disc that lands where another object's copper
    // already ends, or that a neighbouring face refills, removes nothing — the
    // union is the copper that is really there, not the sum of the holes.
    int drilled = 0;
    double drillAreaMm2 = 0.0;
    int withoutNet = 0;     // extruded although the document states no net
    double grossVolumeMm3 = 0.0;  // sum of the objects' films (overlaps counted)
    double unionAreaMm2 = 0.0;    // the layer's copper area, measured on the fused faces
    double unionVolumeMm3 = 0.0;  // unionArea x the layer's copper thickness
    QString unionError;           // named when the fusion could not answer
    FootprintModelBox box;
    std::vector<CopperFamilyRow> families;
};

struct Copper3dReport {
    bool ok = false;
    QString error;

    // what the document holds and what was done with it
    int objects = 0;         // copper-role objects seen (track/arc/pad/via/fill/region)
    int extruded = 0;        // objects that produced copper
    int solids = 0;          // solids added to the assembly
    int refused = 0;         // objects named as not extrudable
    int notOnCopper = 0;     // copper-role objects on a NON-copper layer
    int cutOuts = 0;         // region_hole rings read
    int orphanHoles = 0;     // cut-out rings no island contains
    int holesKnown = 0;      // objects that state `pcb.drill`
    double drillVolumeMm3 = 0.0;   // copper removed by those drills
    // LIB-12: objects whose stated hole is AT LEAST as wide as their copper (a
    // 2.4 mm NPTH pad drawn 2.4 mm round). The cut leaves nothing, so no solid is
    // added — counted and named, and the layer still counts the pad, because the
    // file's own .GTL/.GBL flashes it (S5M0PCBA1: 2 such pads).
    int consumedByDrill = 0;
    QStringList consumedDetail;
    double grossVolumeMm3 = 0.0;   // sum of every object's film
    double unionVolumeMm3 = 0.0;   // sum of the per-layer union volumes
    double overlapVolumeMm3 = 0.0; // gross - union (copper counted twice at crossings)
    double solidVolumeMm3 = 0.0;   // measured on the assembly's copper solids (barrels incl.)
    int layers = 0;
    CopperStack stack;
    FootprintModelBox box;         // XYZ box of every copper solid
    std::vector<CopperLayerReport> layerRows;
    QStringList refusedDetail;     // one line per reason, with the count and names
    QStringList notOnCopperDetail; // one line per (role, layer), with the count
    QStringList warnings;          // named conventions and limits
};

struct Copper3dOptions {
    // Measure the per-layer union (one boolean per layer). On by default: a
    // layer's copper volume is the union's, not the sum of overlapping prisms.
    bool unionArea = true;
};

// Adds the copper solids to `assembly` (owned by the caller, already holding the
// substrate) and measures them. `doc` is read only; `board` is
// `doc.pcbBoard()` (the outline + the stack) and `substrateThicknessMm` its
// whole thickness.
Copper3dReport buildCopper3d(const Document& doc, const QJsonObject& board,
                             double substrateThicknessMm, Document& assembly,
                             const Copper3dOptions& options = Copper3dOptions());

} // namespace pcb
} // namespace viki
