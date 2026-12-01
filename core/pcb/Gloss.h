#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// M7 — gloss / retracing of a route SELECTION (R1, item M7 of
// docs/manques-altium-vs-kicad9-2026-11-29.md).
//
// Altium: Ctrl+Alt+G on a selection reduces corners, shortens the route and
// repairs pad entries; KiCad 9 has no gloss at all ("Cleanup Tracks & Vias" is a
// coarse batch, 9.0 only added multi-track dragging). This module is the headless
// half of that gesture: it takes a set of objects (a query result, a mask-lifted
// selection, an IPC selection) and improves the routes it can improve, or says
// why it did nothing.
//
// ONE OPERATION, TWO EFFECTS. A track chain is a sequence of straight segments.
// At a node where exactly two segments of the SAME net, layer and width meet, the
// pair can be replaced by the chord between their far endpoints. By the triangle
// inequality |P1-P2| <= |P1-N| + |N-P2|, so:
//   * the total length NEVER grows — a chord longer than the path it replaces
//     cannot exist, which is why "length must not increase" is a property here
//     and not a check;
//   * a node whose two segments are collinear (~180°) loses a FAKE corner and one
//     segment while the copper stays where it was — the "merge collinear
//     segments" half of a gloss;
//   * a node that really bends loses a corner and a measurable length — the
//     "retrace" half.
// Both come out of the same evaluation; `GlossOptions::straightenCorners` only
// decides whether the bending nodes are considered at all.
//
// WHAT IT WILL NOT DO, each refusal COUNTED AND NAMED (never silent):
//   * ANCHORED NODES. A node that touches a pad, a via, an arc, a fill, or any
//     other track is where copper meets something that is not this chain. Cutting
//     the corner there would detach the route (a track that ends at a pad centre
//     and leaves diagonally would stop touching the pad). These nodes are the
//     TOPOLOGY, they are counted before and after, and the two sets must be
//     equal — that is the "topology preserved" proof, not a claim.
//   * POURS. A chord that enters a pour of another net is CARVED, exactly as the
//     router does (pcb::carvePoursAround): the fill stops at the clearance the
//     board's own rules ask for, so the chord is copper of its net sitting in its
//     own channel. This used to be a refusal, because a carve did not survive the
//     .PcbDoc export — the writer carried `Regions6` byte for byte (PCB-POURS-EXPORT
//     made it write the carved fill, measured: exported board re-read with the same
//     grid digest, the same pour object counts and DRC 0). A chord whose pour CANNOT
//     be carved (no outline, an unreadable fill, a pour it would empty) is still
//     refused BY NAME, and the leg is put back first: the document is never left
//     with copper inside a fill the file would then state as solid.
//   * CLEARANCE. Every candidate chord is measured by `pcb::probeSegment`
//     (pcb/Drc.h), i.e. by the same rule chain and the same distance the DRC
//     uses. A margin below the requirement rejects the candidate. The candidate
//     is a shape, never a mutation: a refused candidate leaves the document
//     byte-identical.
//   * DIFFERENTIAL PAIRS. A net that belongs to a differential pair declared by
//     the board's design model (Classes6 KIND=6, S5/S6) is LEFT INTACT in v1 and
//     named in the report. Maintaining the coupling of a pair while retracing it
//     is a different piece of work; retracing one net of a pair on its own is
//     exactly the "silently unpaired" failure R1 describes, so it is refused
//     rather than approximated.
//
// Units are millimetres, as everywhere. Nothing here writes a file, reads a
// .PcbDoc or touches CAM. The caller owns the transaction: one TransactionScope
// around `glossBoard` makes the whole gloss ONE undo (proved on the document
// digest).
namespace viki {
namespace pcb {

struct GlossOptions {
    // false = merge collinear joints only (a length-preserving tidy-up); true =
    // also replace bending nodes by their chord (a retrace that shortens).
    bool straightenCorners = true;
    // How far the chord may stray from the corner it replaces, in mm. A retrace
    // stays in the corridor the route already occupies; without a cap the
    // "shortest path" between the ends of two long segments is a diagonal across
    // the board, which is a RE-ROUTE, not a gloss. 0 disables the cap (and says so
    // in the report).
    double maxDeviation = 1.0;
    // How many sweeps over the updated graph. A straightening exposes a new node
    // at the chord's ends, so a chain of jogs collapses over a few passes; the
    // loop stops as soon as a pass changes nothing.
    int maxPasses = 8;
};

struct GlossReport {
    // --- scope (what the caller asked to gloss)
    int selectedObjects = 0; // ids handed in
    int tracks = 0;          // selected straight tracks with a net (the editable scope)
    int vias = 0;            // selected vias: ANCHORS, never moved (named limitation)
    int other = 0;           // selected pads / arcs / fills / regions / net-less artwork
    int diffPairTracks = 0;  // selected tracks left intact because of a declared pair
    QStringList differentialPairs; // "class: net1 / net2" for each pair that touched the selection
    QStringList warnings;

    // --- before / after, measured over the selected tracks
    int segmentsBefore = 0;
    int segmentsAfter = 0;
    int cornersBefore = 0;      // nodes where two selected tracks bend (> 1°)
    int cornersAfter = 0;
    int jointsBefore = 0;       // nodes where two selected tracks are collinear (fake corners)
    int jointsAfter = 0;
    int freeCornersBefore = 0;  // bending nodes the gloss could reach (no anchor)
    int freeCornersAfter = 0;
    double lengthBefore = 0.0;  // mm
    double lengthAfter = 0.0;

    // --- what was done
    int merges = 0;         // collinear joints merged into one segment
    int straightenings = 0; // bending nodes replaced by their chord
    int refusedClearance = 0;
    int refusedPour = 0;    // a chord a pour could not be carved for (named)
    int carvedPour = 0;     // chords the fill WAS carved for (PCB-POURS-EXPORT)
    double carvedArea = 0.0; // mm² of pour copper taken out by those chords
    QStringList carveNotes;  // what carvePoursAround stated, one line each
    int refusedContact = 0;
    int refusedDeviation = 0;
    double maxDeviation = 0.0; // the cap in force, mm (0 = none)
    int passes = 0;

    // --- topology
    int anchorsBefore = 0; // nodes where selected copper meets something it does not own
    int anchorsAfter = 0;
    bool anchorsPreserved = true;

    QStringList refusals; // up to a handful, each naming a node, a net and a reason

    // Ids the caller must drop from any selection it holds (deleted segments).
    std::vector<EntityId> deleted;

    double savedLength() const { return lengthBefore - lengthAfter; }
    int removedSegments() const { return segmentsBefore - segmentsAfter; }
};

// Glosses `objects` (entity ids) inside the OPEN transaction of `doc`.
// `classes`/`rules`/`matrix` are the design model PCBDRC resolves through: the
// guardrail is exactly the board's own rule chain. A document with no design
// model can still be glossed for collinear merges, but the clearance guardrail
// then answers nothing and the report says so — the caller decides.
GlossReport glossBoard(Document& doc, const std::vector<EntityId>& objects,
                       const NetClassSet& classes, const RuleLibrary& rules,
                       const ClearanceMatrix& matrix, const GlossOptions& options = {});

// Human/CLI twin: counters first, then the refusals and the limitations.
QString glossToText(const GlossReport& r, const QString& source);

} // namespace pcb
} // namespace viki
