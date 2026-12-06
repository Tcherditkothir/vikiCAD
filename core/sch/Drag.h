#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "sch/Netlist.h"

// Schematic DRAGGING with a mouse: a symbol (with its pins), a wire (segment),
// a wire END, a label / power port / port, a junction.
//
// The board editor (pcb/Drag.h) already had this gesture. On a SHEET the same
// mouse press did nothing: pcb::dragTargetAt needs pcb.comp / pcb.track tags,
// and there was no core/sch/Drag.* at all. The MUTATION existed (MOVE / COPY /
// ALIGN translate objects) — what was missing was the GESTURE, and a gesture
// that lives only in a canvas event handler cannot be verified, cannot be
// replayed from the CLI, and drifts from the rule it is supposed to follow.
//
// This module is the ONE rule, shared by the canvas, a headless driver and a
// test, on the same two-function contract as pcb/Drag.h:
//
//   sheetDragTargetAt   what a press at a point would grab (priority order);
//   planSheetDrag       PURE and CONST: given a document, a target and two
//                       points, it produces a PLAN, never a mutation. The
//                       canvas paints its preview from the very same item list
//                       the release writes (preview == result, never two
//                       truths);
//   applySheetDrag      writes a plan into an OPEN transaction. The caller owns
//                       the scope, so one drag is one transaction and therefore
//                       one UNDO, whatever the number of entities it moved.
//
// The plan is pure even about its VERDICT: the electrical signature is computed
// on a VIRTUAL ConductorSet (the gathered conductors with the plan's geometry
// applied to their points), never by writing to the document. That is what lets
// the canvas show a REFUSED drag in the alert colour before the finger lets go,
// with nothing half-written.
//
// Rubber-band (the sheet's own rule, the one ALIGN / DISTRIBUTE already prove in
// core/edit/Arrange.cpp): a moved SYMBOL carries the tips of the wires that end
// on its pins — the wire STRETCHES, it does not detach. A moved WIRE carries its
// two ends. A wire END moves that end and the wires of the same node meeting
// there. Every other conductor keeps its place, and a destination that would
// change which pins share a node is REFUSED BY NAME (the pins and the nets), not
// guessed from shapes.
//
// Snapping: the caller snaps the DESTINATION with the same snapQuery / grid it
// uses for a click (broche/fil avant la grille), and passes the snapped points
// in. The plan measures only `to - from`, so a symbol keeps its sub-grid offset.
namespace viki {
namespace sch {

enum class SheetDragKind { None, Symbol, Wire, WireEnd, Label, Port, Junction };

// "none" | "symbol" | "wire" | "wire-end" | "label" | "port" | "junction" —
// the vocabulary a report and `query ui` publish, so a proof names the gesture.
const char* sheetDragKindName(SheetDragKind kind);

// What a press at `point` would grab, in the card's priority order:
//   symbol (with its pins) > wire (segment) > wire end > label/port > junction.
// `tolerance` is the canvas pick tolerance in millimetres, so the gesture grabs
// what the click would have selected. A pin flattened out of a SYMBOL block has
// no document entity, so a symbol is resolved by the designator its typed pins
// carry (sch.comp) or, for a template-placed SYMBOL, by the insert DESIGNATOR.
struct SheetDragTarget {
    SheetDragKind kind = SheetDragKind::None;
    EntityId id = kInvalidEntityId; // the grabbed document entity (wire/label/…)
    QString object;                 // designator / net label text / "<net>" …
    QString ref;                    // designator for a symbol
    QString net;                    // the named node, when there is one
    QString role;                   // sch.role of the grabbed entity
    Vec2d anchor;                   // the connection point / grabbed vertex
    // For WireEnd: which vertex of the wire, and whether the press was near it.
    int vertex = -1;
    bool atStart = false;
    // Non-empty: there IS something here but it cannot be dragged, and this is
    // why (a bus, a sheet symbol, a glyph…).
    QString refusal;
};

// The plan of a drag: every entity it touches. For a polyline whose vertices
// change, `polyline` holds the NEW positions; empty = translate the whole
// entity by plan.delta. A label's electrical anchor (sch.connx/conny) is
// carried by applySheetDrag from the same delta, so the netlist still names the
// node the label was moved onto.
struct SheetDragItem {
    EntityId id = kInvalidEntityId;
    std::vector<Vec2d> polyline; // empty = translate
};

struct SheetDragPlan {
    bool ok = false;
    QString error;   // the named refusal (empty when ok)
    SheetDragKind kind = SheetDragKind::None;
    QString object;
    QString ref;
    QString net;
    Vec2d from, to, delta;
    std::vector<SheetDragItem> items;
    int entities = 0;  // entities whose geometry the plan changes
    int followed = 0;   // items that FOLLOWED another one (rubber-band), not counted apart
    QStringList notes;  // named consequences: what followed, what did not
    // The electrical verdict, PURE: a signature of the sheet's connectivity
    // BEFORE and AFTER the plan (see structuralSignature), equal when the drag
    // changes no connection. `refused` pins are named in `changedPins`.
    bool wiringChecked = false;
    bool wiringRefused = false;
    QStringList changedPins; // "R2/1: 'NetC1' → 'GND'", named by the netlist
    QString signatureBefore;
    QString signatureAfter;
    QString signature;  // "nets 7 · broches 22 · identical"
};

// What a press at `point` grabs.
SheetDragTarget sheetDragTargetAt(const Document& doc, const Vec2d& point, double tolerance);

// PURE and CONST. `from` is where the object was grabbed, `to` where the
// pointer is (already snapped by the caller): the drag is the translation
// `to - from`. Produces a plan, never a mutation. On a net conflict the plan
// comes back ok == false with error / changedPins named and items EMPTY.
SheetDragPlan planSheetDrag(const Document& doc, const SheetDragTarget& target,
                            const Vec2d& from, const Vec2d& to);

// Writes the plan. Requires an OPEN transaction (it refuses otherwise, exactly
// as pcb::applyDrag does) — one drag is one UNDO. `written` receives the report
// the canvas and a test both publish. Returns false when nothing was written.
bool applySheetDrag(Document& doc, const SheetDragPlan& plan,
                     SheetDragPlan* written = nullptr);

// THE whole gesture, for a caller that owns no transaction (a command, a test):
// plan + apply inside ONE transaction. The canvas does NOT use this — it owns
// the transaction so the preview and the write stay one truth — but a headless
// driver and the proof do, so the mouse and the API cannot disagree.
SheetDragPlan performSheetDrag(Document& doc, const SheetDragTarget& target,
                               const Vec2d& from, const Vec2d& to);

// The sheet's electrical signature, PURE: one line per net, each a sorted list
// of its pins (ref/pin), INDEPENDENT of the auto-generated "NetC<n>" names. Two
// states with the same pin groups describe the same wiring. A virtual
// ConductorSet (post-plan geometry) can be signed without touching the document.
QString structuralSignature(const Netlist& nl);

} // namespace sch
} // namespace viki
