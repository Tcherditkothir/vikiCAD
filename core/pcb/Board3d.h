#pragma once

#include <memory>
#include <vector>

#include <QString>
#include <QStringList>

#include "geom/Vec2d.h"
#include "pcb/Copper3d.h"    // Copper3dReport (the level 2 films)
#include "pcb/Footprint3d.h" // FootprintModelBox (OCCT-free box)

// THE BOARD IN 3D — substrate + the placed components (card LIB-8).
//
// Two measured facts decide the whole composition:
//
//   1. THE CONTOUR comes from the document's own "pcb_board" object, which the
//      .PcbDoc importer fills from `Board6` (io/altium/Board6Io.h). It is the
//      board's outline as the file states it (S5M0PCBA1: 13 segments, 90.000 x
//      50.000 mm) — never a pour, never a bounding box of the copper. A document
//      that carries no outline is REFUSED BY NAME: an invented rectangle would
//      be a board nobody drew.
//   2. THE THICKNESS comes from the layer stack the same stream states (S5M0:
//      two 1.4 mil copper layers, a 12.6 mil FR-4 core, two 0.4 mil solder-resist
//      layers = 16.2 mil = 0.41148 mm). `THICK <mm>` overrides it, and a board
//      that states no stack falls back to the IPC-ish 1.600 mm DEFAULT, named as
//      such — never silently.
//
// The board's frame: z = 0 is the TOP face (the plane the 2D view draws), so the
// substrate occupies z in [-t, 0], a top-side body stands on z = 0, and a
// bottom-side body hangs below it after the measured half-turn about X
// (pcb/Placement3d.h).
//
// IT IS A VIEW, NOT A MUTATION. `doc` is read only: the composed solids go into
// a THROWAWAY `Document` the caller owns (shown by the 3D view, exported to STEP
// on request). Nothing is added to the board, so the document digest before and
// after PCB3D is the same string — and that is asserted, because "a view" and
// "an edit" are the two things a user cannot tell apart by looking.
namespace viki {

class Document;

namespace pcb {

// What the composition must say when it cannot do what was asked.
struct Board3dOptions {
    double thicknessMm = 0.0; // 0 = the stack's own sum (or the named default)
    QString stepPath;         // non-empty = also write the assembly there
    // LEVEL 2 (card LIB-11): also extrude the copper — tracks and arcs, pads, vias,
    // fills and pours — as films on the board's faces. Off by default: `PCB3D`
    // alone is exactly what LIB-8 delivered, and the copper is asked for by name.
    bool copper = false;
};

// One component of the board, as the composition handled it.
struct Board3dComponentRow {
    QString designator;
    QString pattern;
    int altiumLayer = 0;      // 1 top, 32 bottom, 0 = the table states none
    Vec2d origin;
    double rotationDeg = 0.0;
    bool bottom = false;
    // "placed" | "no-footprint" | "no-model" | "unreadable"
    QString state;
    QString detail;           // the NAMED reason when not placed
    int solids = 0;
    FootprintModelBox box;    // the placed body's box, board frame
    double sinkMm = 0.0;      // how far the body enters the substrate (0 = clear)
    double gapMm = 0.0;       // how far it floats above/below it (0 = in contact)
};

struct Board3dReport {
    bool ok = false;
    QString error;            // the NAMED reason when !ok

    // ---- the substrate
    bool hasOutline = false;
    QString outlineSource;    // "pcb_board" (+ the stream it came from)
    QString outlineLayer;
    int outlineVertices = 0;
    int outlineArcs = 0;
    double outlineAreaMm2 = 0.0;
    FootprintModelBox outlineBox;    // XY box of the contour, z = 0
    double thicknessMm = 0.0;
    QString thicknessSource;         // "stack (...)" | "THICK <mm> (stated)" | "default 1.600 mm"
    double stackThicknessMm = 0.0;   // what the board states, even when overridden
    QStringList stackLines;          // one line per physical layer
    double substrateVolumeMm3 = 0.0; // measured on the OCCT prism
    double expectedVolumeMm3 = 0.0;  // area x thickness — the arithmetic cross-check
    FootprintModelBox substrateBox;  // OCCT box of the prism

    // ---- the components
    int components = 0;
    int placed = 0;
    int withoutModel = 0;
    int missingFootprint = 0;
    int unreadable = 0;
    int bottomSide = 0;
    int bodySolids = 0;
    QStringList missingFootprintDesignators;
    QStringList withoutModelDesignators;
    QStringList unreadableDesignators;
    QStringList bottomDesignators;
    // Bodies that would run INTO the board's body (sinkMm > 0) or float clear of
    // it (gapMm > 0): named with their number, never corrected.
    int overlapping = 0;
    QStringList overlappingDesignators;
    int floating = 0;
    QStringList floatingDesignators;
    FootprintModelBox assemblyBox;   // substrate + every body
    std::vector<Board3dComponentRow> rows;

    // ---- the copper (card LIB-11; only when Board3dOptions::copper)
    bool copperRequested = false;
    Copper3dReport copper;

    // ---- the optional export
    bool exported = false;
    QString stepPath;
    qint64 stepBytes = 0;
    QString exportError;

    QStringList warnings;            // what is named, never silently dropped
};

// Composes the board. `assembly`, when given, receives every solid (the
// substrate first, then one entity per placed body, tagged `pcb.body3d` +
// `pcb.comp` + `pcb.side`); the caller owns it. `doc` is never written.
Board3dReport buildBoard3d(const Document& doc, const Board3dOptions& options,
                           std::unique_ptr<Document>* assembly = nullptr);

} // namespace pcb
} // namespace viki
