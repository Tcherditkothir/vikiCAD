#pragma once

#include <cmath>

#include <TopoDS_Shape.hxx>

#include "geom/Vec2d.h"
#include "pcb/FootprintLib.h" // FootprintModelRef

// THE 3D PLACEMENT OF A BODY, in ONE place (cards LIB-5 and LIB-8).
//
// Two composed transforms decide where a component's 3D body lands, and both
// were read off the two reference boards rather than invented:
//
//   * THE MODEL, in the FOOTPRINT's frame — M_fp = T(offset) · Rz · Ry · Rx · S.
//     Both library formats state exactly those six numbers and never a
//     geometry (io/altium/PcbLibIo.h, io/kicad/KicadModIo.h), and the order is
//     the one KiCad's own viewer applies. Uniform scale is a similarity and
//     gp_Trsf carries it exactly; a per-axis scale is not and needs gp_GTrsf.
//
//   * THE COMPONENT, in the BOARD's frame — M_board = T(origin) · Rz(rotation),
//     and for a part on the BOTTOM side · Rx(180 deg) BEFORE that rotation.
//     That last composition is MEASURED, not assumed: `LED_1655` sits three
//     times on S5M0PCBA1 — once on top (D7, rotation 180) and twice on the
//     bottom (D8, D9, rotation 90). De-rotated into the footprint frame, the
//     bottom pads are the top pads with Y NEGATED (pad 1 (-2.45,+1.60) becomes
//     (-2.45,-1.60), and so on for all four), which is exactly a half-turn
//     about the X axis: the part is turned OVER, not mirrored in 3D. The body
//     follows its pads, so the same half-turn places it — and that is why the
//     bottom bodies hang below the board's top face instead of standing on it.
//
// The board's own frame: X/Y are the document's millimetres, and z = 0 is the
// TOP face of the substrate (the plane the 2D view draws), so the board's body
// occupies z in [-thickness, 0].
namespace viki {
namespace pcb {

// A 3x4 affine matrix, column-vector convention: p' = L·p + t.
struct Placement3d {
    double l[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    double t[3] = {0.0, 0.0, 0.0};
};

Placement3d compose(const Placement3d& a, const Placement3d& b); // a ∘ b: b first, then a
Placement3d translation(double x, double y, double z);
Placement3d scaling(double sx, double sy, double sz);
Placement3d rotationX(double deg);
Placement3d rotationY(double deg);
Placement3d rotationZ(double deg);

// The model's own placement in the footprint's frame: scale, then rotation
// (Rz·Ry·Rx — X applied first), then offset.
Placement3d modelPlacement(const FootprintModelRef& m);

// The board placement of one component. `bottom` adds the measured half-turn
// about X that turns a part over onto the far side of the board.
Placement3d componentPlacement(const Vec2d& origin, double rotationDeg, bool bottom);

// Applies a placement to a shape (copy). A null result means the transform
// failed, which the caller must treat as a named error.
TopoDS_Shape transformed(const TopoDS_Shape& shape, const Placement3d& m);

} // namespace pcb
} // namespace viki
