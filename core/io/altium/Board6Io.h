#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <vector>

#include "geom/Vec2d.h"

// THE BOARD ITSELF, as Altium's `Board6` stream states it (card LIB-8).
//
// Until this file existed the .PcbDoc reader skipped `Board6` by name ("the
// board OUTLINE stream (Board6) is not read — the copper pours in Regions6
// already delimit the board", io/PcbDocIo.h). That was true for a 2D viewer
// and false for a 3D one: a substrate needs the CONTOUR and the THICKNESS, and
// neither is a pour.
//
// What the stream holds, measured on the two S5M0 boards:
//
//   * ONE record: `u32 length` then a run of ASCII `|KEY=VALUE` properties —
//     the same framing as Nets6 / Components6 / Polygons6. The record carries
//     the board's settings first (grids, sheet, the layer stack) and then a
//     nested POLYGON object whose vertices are `KINDn` / `VXn` / `VYn` /
//     `CXn` / `CYn` / `SAn` / `EAn` / `Rn`.
//   * The polygon is the BOARD OUTLINE, in Altium's own units stated in the
//     value ("6889.7639mil"). S5M0PCBA1 states 13 straight segments spanning
//     x 85.000..175.000, y 10.000..60.000 mm — a 90 x 50 mm board, which is
//     the size the copper extents (90.05 x 50.05, half a track wider on each
//     side) and KiCad's Edge.Cuts outline already agreed on.
//   * `KINDn` 0 is a straight segment from this vertex to the next; 1 is an
//     ARC from this vertex to the next, centred at (CXn,CYn) with radius Rn and
//     start/end angles SAn/EAn in degrees counter-clockwise. S5M0PCBB1 uses 4
//     of them (rounded corners of a small board): the centre sits at Rn from
//     BOTH ends and SAn/EAn match the angles of those ends to 1e-3 deg — which
//     is the check `arcFits()` applies before an arc is flattened. An arc that
//     does not pass it is REFUSED BY NAME, never drawn from a guess.
//   * The layer stack is stated beside the outline, as
//     `V9_STACK_LAYER<n>_{NAME,COPTHICK,DIELHEIGHT,DIELMATERIAL,DIELTYPE}`
//     (the older writer states the same table as `LAYER_V8_<n>_*`). Only the
//     layers that state a height are physical: on S5M0PCBA1 the stack is
//     Top Layer 1.4 mil copper + Dielectric 1 12.6 mil FR-4 + Bottom Layer
//     1.4 mil copper + two 0.4 mil solder-resist layers = 16.2 mil = 0.41148 mm.
//     The breakdown is carried in the result so a reader can recompute the sum
//     instead of trusting it.
namespace viki {
namespace altium {

// One physical layer of the stack, as the board states it.
struct BoardStackLayer {
    QString name;      // "Top Layer", "Dielectric 1", "Top Solder", ...
    QString kind;      // "copper" | "core" | "prepreg" | "solder-resist" | "other"
    double heightMm = 0.0;
    QString material;  // "FR-4", "Solder Resist", or empty
};

struct Board6Outline {
    bool ok = false;
    QString error;    // the NAMED reason when !ok
    QString layer;    // the LAYER the polygon record states ("TOP", "UNKNOWN", ...)
    std::vector<Vec2d> vertices; // mm; the ring is CLOSED, the first point is not repeated
    int segments = 0; // vertices stated as a straight segment (KIND 0)
    int arcs = 0;     // vertices stated as an arc (KIND 1) and flattened, 16 segments each
    double areaMm2 = 0.0;
    double xMin = 0.0, yMin = 0.0, xMax = 0.0, yMax = 0.0;
};

struct Board6Info {
    Board6Outline outline;
    std::vector<BoardStackLayer> stack;
    double stackThicknessMm = 0.0; // the sum of every stated physical height
    QString stackSource;           // "V9_STACK" | "LAYER_V8" | "" (the stream states none)
    QStringList warnings;          // what is named, never silently dropped
};

// Parses `Board6/Data`. A stream of zero bytes (a board that states no outline)
// answers `outline.ok == false` with a sentence, not a failure of the caller.
Board6Info readBoard6(const QByteArray& data);

} // namespace altium
} // namespace viki
