#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/Drc.h"

// PCB-A3 — DRAGGING with a mouse: a component, a track SEGMENT, a track END.
//
// The board editor could move things only by typing: `REPOSITION` for a part,
// `PCBTRACKMOVE` for a track end. The gesture was missing, and a gesture that
// exists only in a canvas event handler cannot be verified, cannot be replayed
// from the CLI, and drifts from the command it is supposed to be.
//
// This module is the ONE rule, shared by both faces:
//
//   plan        — pure, const: given a document, what is grabbed and where it
//                 would go. It produces a PLAN, never a mutation, so the canvas
//                 can paint the preview from the very same list the release
//                 will write (mouse preview and command result cannot differ);
//   applyDrag   — writes a plan into an OPEN transaction. The caller owns the
//                 scope, so a drag is one transaction and therefore one UNDO,
//                 whatever the number of entities it moved.
//
// What each gesture means, measured against the boards rather than invented:
//
//   COMPONENT  a .PcbDoc imported by S5 is a flat drawing: a part is the SET of
//              entities tagged `pcb.comp` (its pads, its designator). Dragging a
//              part translates that whole set by one delta — pads and designator
//              together, which is exactly what `REPOSITION` already does.
//
//   SEGMENT    the segment moves as a whole (both ends), and every straight
//              track of the SAME net and layer that ends on either end follows,
//              so the route bends instead of tearing. It is REFUSED by name when
//              an end sits on copper of the same net that cannot follow it — a
//              pad, a via, an arc: moving the segment would silently detach the
//              route from that anchor. The refusal says which anchor, and points
//              at the gesture that does the right thing instead (drag that END).
//
//   END        the gesture of `PCBTRACKMOVE`: one end moves, the copper of the
//              same net and layer that ends there follows (pcb::moveTrackEnd).
namespace viki {
namespace pcb {

enum class DragKind { None, Component, Segment, Endpoint };

// "none" | "component" | "segment" | "endpoint" — the vocabulary a report and
// `query ui` publish, so a proof names the gesture it made.
const char* dragKindName(DragKind kind);

// What a press at a point would grab — the answer `query ui` publishes and the
// canvas arms its gesture with, so hover, press and a headless driver agree.
struct DragTarget {
    DragKind kind = DragKind::None;
    EntityId id = kInvalidEntityId; // the grabbed entity (a track; a pad or text)
    QString object;                 // designator, or "<net> on layer <n>"
    QString ref;                    // component designator (kind == Component)
    QString net;
    int layer = 0;
    Vec2d anchor;   // the component anchor / the point of the track that was hit
    bool atStart = false; // endpoint: the grabbed end is the track's FIRST vertex
    // Non-empty: there IS something here but it cannot be dragged, and this is
    // why (a via end, a masked pad, a part not on the board).
    QString refusal;
};

// The plan of a drag: every entity it touches and, for a polyline whose vertices
// change, the new positions. A pad, a designator or a region is translated as a
// whole (`polyline` empty + plan.delta).
struct DragItem {
    EntityId id = kInvalidEntityId;
    // New vertices for a polyline whose shape changes (segment / endpoint
    // drags). Empty = translate the whole entity by plan.delta.
    std::vector<Vec2d> polyline;
};

struct DragPlan {
    bool ok = false;
    QString error;   // the named refusal (empty when ok)
    DragKind kind = DragKind::None;
    QString object;  // designator, or "<net> on layer <n>"
    QString ref;
    QString net;
    int layer = 0;
    Vec2d from, to, delta;
    std::vector<DragItem> items;
    int entities = 0;  // entities whose geometry the plan changes
    int dragged = 0;   // items that FOLLOWED another one (neighbours), not counted apart
    QStringList notes; // named consequences: what did NOT follow, and why
    // PCB-UX2 — the NODE the stretch turns on (an end, or the two joints' first) and
    // the same-net copper sitting there that CANNOT follow, named with its point
    // ("pad D10.1 at (166.250, 46.300)"). The plan NAMES them; the release MEASURES
    // whether the net actually came apart (DragOutcome::join) and refuses by name.
    Vec2d node;
    QStringList anchors;
};

// Which object a press at `point` grabs. `tolerance` is the canvas pick
// tolerance in millimetres, so the gesture grabs what it would have selected.
DragTarget dragTargetAt(const Document& doc, const Vec2d& point, double tolerance);

// The three plans. `from` is where the object was grabbed, `to` where the
// pointer is: the drag is the translation `to - from`, so a part keeps its
// sub-grid offset unless the caller snapped the points (the canvas snaps the
// DELTA to the grid, see CanvasWidget::mouseMoveEvent).
DragPlan planComponentDrag(const Document& doc, const QString& ref, const Vec2d& from,
                           const Vec2d& to);
DragPlan planSegmentDrag(const Document& doc, EntityId track, const Vec2d& from,
                         const Vec2d& to, double tolerance);
DragPlan planEndpointDrag(const Document& doc, EntityId track, const Vec2d& from,
                          const Vec2d& to, double tolerance);

// Writes the plan. Requires an OPEN transaction (it refuses otherwise, exactly
// as pcb::moveTrackEnd does) — one drag is one UNDO. `written` receives the
// report the command and the canvas both publish.
bool applyDrag(Document& doc, const DragPlan& plan, DragPlan* written = nullptr);

// One violation, named the way a report must name it: the check, the two nets,
// the layer, the measurement and the requirement.
QString dragViolationName(const DrcViolation& v);

// THE gesture, whole: the plan is written inside ONE transaction, and the design
// rules are run AROUND the move, so a drag that creates a short says so instead
// of leaving it to whoever runs PCBDRC next. One function, so the mouse and the
// command cannot answer to the rules differently.
struct DragOutcome {
    DragPlan plan; // the written plan (ok == false on refusal, error named)
    bool hasDesign = false;   // the document declares no design model: nothing to compare
    int violationsBefore = 0;
    int violationsAfter = 0;
    QStringList namedAfter;   // every violation present after the move, by name
    int notListedAfter = 0;   // the report's cap: how many were not spelled out

    // PCB-UX2 — THE CONNECTIVITY GUARD, and it is the card's own instrument.
    //
    // A stretch gesture answers for the net it stretches. The copper that CANNOT
    // follow an end (a pad, a via, an arc: pcb::trackNodeAt's `anchors`) stays
    // where it is, so the move could tear the net in two — and a torn net is
    // exactly the practitioner's complaint (« le cuivre se retrouve séparé »).
    // The honest answer is not a guess from shapes but the measurement A1 already
    // gave us: the net's own ratsnest. The move is written INSIDE the transaction,
    // the net is counted, and if it is in more islands than before the transaction
    // is ROLLED BACK and the gesture is refused by name — never half a gesture,
    // never a tear written silently.
    //
    // An anchor the copper can AFFORD to leave (the end stays inside the same
    // pour, another track still reaches that pad) measures zero new island and
    // commits: the guard refuses on the measurement, not on the shape.
    struct JoinGuard {
        bool ran = false; // the net was measured (an END or SEGMENT drag with a net)
        QString net;
        int islandsBefore = 0;
        int islandsAfter = 0; // 0 when the guard did not run
        int edgesBefore = 0;
        int edgesAfter = 0;
        bool refused = false;
    } join;
};
DragOutcome performDrag(Document& doc, const DragPlan& plan, bool checkDrc = true);

} // namespace pcb
} // namespace viki
