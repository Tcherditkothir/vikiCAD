#pragma once

#include <vector>

#include "doc/Document.h"

namespace viki {

// Geometric picking over flattened primitives — exact for lines, within the
// flattening chord tolerance for curves (well under a pixel in practice).
namespace hittest {

// Closest entity within `tolerance` (world units) of `point`; 0 if none.
EntityId pick(const Document& doc, const Vec2d& point, double tolerance);

// E2 — THE PICK PRIORITY of a CAM-style board editor, made explicit instead of
// left to the traversal order.
//
// A click on a board lands on whatever is drawn ON TOP at that pixel: the drill
// and the top overlay before the top copper, the top copper before the bottom
// copper. That is not a new convention invented here — it is the ORDER THE
// RENDERER ALREADY PAINTS IN (Layer::rank, lower paints first; see
// CanvasWidget::paintDocument and doc/GerberRole.h). "What you see is what you
// pick" is the rule, and it is the reason a silkscreen designator can be
// clicked even when a pad sits under it.
//
// The full order, applied in this order:
//   1. layer rank DESC          — the layer painted last wins (top of the stack)
//   2. PAD before anything      — a pad is the terminal a draughtsman clicks; on a
//                                 real board a net-less track or a pour ring
//                                 crosses its centre (measured on S5M0PCBA1)
//   3. stroke before AREA       — a line drawn exactly here beats "inside this
//                                 pour": on a board with a ground pour covering
//                                 most of the layer, containment would otherwise
//                                 take every click away from the tracks
//   4. distance ASC             — within one layer, the nearest geometry wins
//   5. draw order DESC          — then the last drawn, exactly as before
//
// On a document whose layers all share the default rank (any 2D sketch) rule 1
// is inert and the answer is the nearest entity, as it always was. pick() keeps
// that historical nearest-first contract (TRIM/ERASE targets, the schematic
// canvas); pickTopmost() is the CLICK rule the board uses.
struct PickHit {
    EntityId id = kInvalidEntityId;
    int layerRank = 0;
    double distance = 0.0; // mm, point -> nearest primitive of the entity
    int drawIndex = 0;     // position in Document::drawOrder()
    // true when the point is INSIDE a solid board area (pad/fill/region) rather
    // than on one of its strokes. Such a candidate loses to a stroke hit of the
    // same layer — see the order above.
    bool contained = false;
    // pcb.role == "pad": the tie-break rule 2.
    bool isPad = false;
};

// Every entity within `tolerance` of `point`, sorted by the priority above
// (index 0 = the one a click selects). The full stack is what lets an agent —
// or a proof — say WHY that object was chosen.
std::vector<PickHit> pickStack(const Document& doc, const Vec2d& point,
                               double tolerance);

// pickStack(...).front(), or kInvalidEntityId when nothing is within reach.
EntityId pickTopmost(const Document& doc, const Vec2d& point, double tolerance);

// Entities fully inside `box` (window selection).
std::vector<EntityId> window(const Document& doc, const BBox2d& box);

// Entities inside OR touching `box` (crossing selection).
std::vector<EntityId> crossing(const Document& doc, const BBox2d& box);

} // namespace hittest

} // namespace viki
