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
//
// PCB-20 — A TRACK END THAT SITS INSIDE A PAD. On S5M0PCBA1 a track ends inside a
// pad almost every time, and `hittest::pickTopmost` gives the pad the press
// (a pad is the terminal a draughtsman clicks, render/HitTest.h rule 2). The pad
// therefore wins the CLICK — which is what "click a pad to light its net" needs —
// and it also won the DRAG, so the hand that meant to stretch the track moved the
// PART and left the copper torn.
//
// The two claims are both legitimate and they land on the same pixels, so neither
// can simply outrank the other: measured on the board, 94 of 202 pads have a
// net-carrying end within the click tolerance of their centre, and 10 of 48 parts
// would keep no pad left to grab if the end won everywhere. The arbitration is
// therefore EXPLICIT rather than silent — the gesture says which claim it means:
//
//   DragIntent::Select       what a click would have grabbed (unchanged default);
//   DragIntent::StretchEnd   the END of the straight track under the pointer,
//                            whatever covers it — the Shift+drag gesture.
//
// Whichever claim the press arms, `stretch` NAMES the other one when it exists,
// so a report (and the command bar) can say "net MCLR ends on this pad: Shift+drag
// stretches it" instead of letting the hand find out by tearing the copper.
struct StretchClaim {
    EntityId id = kInvalidEntityId; // the straight track whose end is here
    QString net;
    int layer = 0;
    Vec2d node;      // the end the gesture would move
    bool atStart = false;
    bool valid() const { return id != kInvalidEntityId; }
};

enum class DragIntent {
    Select,     // the CLICK's answer — the default, byte for byte what it was
    StretchEnd, // Shift+drag: reach for the track end under the pointer
};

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
    // PCB-20 — the OTHER claim on this point, when there is one: a track end that
    // the armed gesture is not moving. Empty (id == kInvalidEntityId) when the
    // press is not on a track end and nothing was set aside.
    StretchClaim stretch;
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
//
// `intent` is the gesture's own statement of what it means when two claims share
// the point (see DragIntent): Select is the click's answer and the default, so
// every existing caller keeps its behaviour exactly. StretchEnd reaches for the
// track END under the pointer and falls back to Select when there is none.
DragTarget dragTargetAt(const Document& doc, const Vec2d& point, double tolerance,
                        DragIntent intent = DragIntent::Select);

// The track END the pointer is on, if any: the nearest end of a STRAIGHT track
// within `tolerance`, net-carrying ends first at equal distance, then the higher
// layer in the paint order. Returned invalid when no end is in reach. This is the
// claim `DragIntent::StretchEnd` arms and the one a Select answer reports as
// `stretch`, so the two can never disagree about where it is.
StretchClaim stretchEndAt(const Document& doc, const Vec2d& point, double tolerance);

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
