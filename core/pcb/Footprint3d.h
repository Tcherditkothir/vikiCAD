#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"

// THE 3D BODY OF A FOOTPRINT — the LINK between a library footprint and the
// STEP file it references (card LIB-5).
//
// What this file adds, and what it deliberately does not:
//
//   * a READ of the reference (pcb/FootprintLib.h `FootprintModelRef`: path,
//     scale, offset, rotation — both formats state exactly that and never a
//     geometry);
//   * the LOAD of the file it names, through the one STEP reader the project
//     has (io/StepIo.h — XCAF, so colour and part names survive);
//   * the MEASURE of the model in the FOOTPRINT'S frame, placement applied:
//     scale, then rotation (Rz · Ry · Rx, X first — the order KiCad's own
//     viewer applies and the one Altium's ROTX/ROTY/ROTZ states), then offset;
//   * the HEIGHT CHECK against the footprint's declared height, with a written
//     tolerance: a difference beyond it is SIGNALLED with its number, never
//     corrected in silence;
//   * the PLACEMENT of one body solid per model solid on a board document, at
//     the position and rotation the document's Components6 table states for
//     every component whose PATTERN names this footprint.
//
// WHAT IT IS NOT: a renderer (materials and the board substrate belong to
// PCB3D, card LIB-8, which composes the whole board from these same placements),
// a mesher, or a second geometry model — a body is an ordinary `SolidEntity`,
// the same object EXTRUDE and STEP import produce, tagged `pcb.body3d` +
// `pcb.comp` so it belongs to its component and can be replaced without touching
// anything else.
//
// "NO MODEL" IS A NORMAL ANSWER. Most libraries state none: a footprint without
// a 3D body stays a usable footprint (FOOTPRINT pours it, FOOTLIB lists it), and
// `loadFootprintModel` returns `stated == false` with a sentence, not a failure.
namespace viki {

class Document;

namespace pcb {

struct FootprintEntry;

// A box in millimetres. Plain doubles on purpose: this header is OCCT-free, so
// the callers that only want numbers never pull TopoDS into their translation
// unit (the trap io/altium/PcbLibWriter.h already documents).
struct FootprintModelBox {
    bool valid = false;
    double xMin = 0.0, yMin = 0.0, zMin = 0.0;
    double xMax = 0.0, yMax = 0.0, zMax = 0.0;

    double width() const { return xMax - xMin; }
    double depth() const { return yMax - yMin; }
    double height() const { return zMax - zMin; }
};

// THE WRITTEN TOLERANCE of the height check, in millimetres. It is quoted in
// every report that applies it, so a reader of the output knows what "agrees"
// meant. Chosen from the measurement of the reference part (SOT230, declared
// 1.800 mm against a vendor STEP body) and left changeable per call (`TOL <mm>`
// in FOOTPRINT3D) rather than baked into the verdict.
inline constexpr double kModelHeightToleranceMm = 0.25;

// One component of the document, as the body was placed for it.
struct FootprintBodyPlacement {
    QString designator;
    Vec2d origin;            // Components6 X/Y (mm)
    double rotationDeg = 0.0; // Components6 rotation, document degrees (CCW)
    int altiumLayer = 0;     // 1 top, 32 bottom (0 = the table states none)
    int solids = 0;          // model solids placed for this component
    FootprintModelBox worldBox; // the placed body's box, board frame
    bool mirrored = false;   // bottom side: the measured half-turn about X was applied
};

struct FootprintModelReport {
    bool ok = false;         // the model was LOADED and measured
    bool stated = false;     // the footprint states a reference at all
    bool placed = false;     // at least one body went into the document
    QString error;           // the NAMED reason when !ok

    QString path;            // the reference as the footprint states it
    QString resolvedPath;    // the file that was read (absolute)
    qint64 bytes = 0;
    int solids = 0;          // solids the STEP file carried
    int notes = 0;           // sidecar notes the STEP reader reported

    FootprintModelBox modelBox; // footprint frame, placement applied

    double statedHeightMm = 0.0; // the footprint's own declared height (0 = none)
    double modelHeightMm = 0.0;  // the model's Z extent, footprint frame
    double heightDeltaMm = 0.0;  // model − stated
    double toleranceMm = kModelHeightToleranceMm;
    bool heightAgrees = true;    // within tolerance, or nothing to compare

    std::vector<FootprintBodyPlacement> placements;
    int entitiesAdded = 0;   // bodies written on the document
    int entitiesRemoved = 0; // bodies of the same components replaced
    QStringList warnings;    // what is NAMED, never silently dropped
};

// Loads the model the entry references, measures it in the footprint frame, and
// — when `doc` is not null — places a body for every component of that document
// whose Components6 PATTERN names this footprint. `doc == nullptr` measures only
// and touches nothing.
//
// A footprint that states no model returns ok=false, stated=false and a
// sentence: the caller reports "no model" instead of failing the command.
FootprintModelReport loadFootprintModel(Document* doc, const FootprintEntry& entry,
                                        double toleranceMm = kModelHeightToleranceMm);

} // namespace pcb
} // namespace viki
