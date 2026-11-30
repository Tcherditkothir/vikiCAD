#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/DesignRules.h"
#include "pcb/Gloss.h"
#include "pcb/NetClass.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

// PCB-B6 (M8) — ACTIVEROUTE: route a BUNDLE of nets along a hand-drawn guide
// (the "river"), each net in its own lane, each lane measured against the
// board's own rules before a single segment is written.
//
// WHAT THIS IS. Altium's ActiveRoute takes a set of connections and a guide the
// user drags across the board, and lays every connection along that guide,
// spacing them by their own widths and clearances. This module is the headless
// half of that gesture, reduced to what can be PROVED on this repository's own
// instruments: no autorouter, no topology change, no pin swapping.
//
// THE MODEL, stated rather than implied.
//   * The bundle is a list of nets. Each net must still MISS exactly ONE
//     connection, and that connection is what the ratsnest (pcb/Ratsnest.h,
//     A1) already names: its two anchors are the pad CENTRES the lane has to
//     join. A net that is already complete is SKIPPED and counted; a net that
//     still misses two or more connections is REFUSED BY NAME — routing a net
//     whose copper is in three islands is a different gesture, and pretending
//     otherwise would silently route one of them.
//   * The guide is a polyline in millimetres. It is the corridor's REFERENCE
//     line; each net's lane is that polyline offset laterally. The offset is
//     SEEDED at the lateral position of the net's own start anchor and pushed
//     out only as far as the pitch demands, because a centred packing would draw
//     every fan-in tail across its neighbour's pad.
//   * LANE ORDER IS DERIVED, NOT TYPED. The nets are ordered by where their
//     start anchor falls on the normal of the guide's FIRST segment. That is
//     what makes the fan-in and the fan-out not cross each other; a caller's
//     order is not a request this function can honour without drawing crossing
//     tails, so it does not pretend to.
//   * THE PITCH IS ASKED FOR, NEVER GUESSED. Between two adjacent lanes the
//     distance is width_i/2 + gap + width_{i+1}/2, where width comes from the
//     net's Width rule (pcb/Route.h `resolveRouteStyle`, the same chain PCBROUTE
//     uses) and gap from `requiredClearance` (pcb/Drc.h, the same chain PCBDRC
//     uses) for the pair track/track on the route's layer. An unanswered gap is
//     a REFUSAL, not a zero: a board that states no clearance cannot be bundled.
//   * A LANE IS AN OFFSET POLYLINE. Each guide vertex is offset by the mitre of
//     its two segments (cap: a direction change sharper than ~78° is refused by
//     name rather than producing a spike that the probe would then refuse for a
//     misleading reason).
//
// NOTHING IS WRITTEN BEFORE THE WHOLE BUNDLE HAS BEEN MEASURED. The module runs
// a MEASURE pass over every hop of every lane with `pcb::probeSegment` — the
// same rule chain, the same distance and the same tolerance as the DRC that
// runs afterwards — and only then the WRITE pass. In STOP a refused hop means
// the bundle is abandoned WHOLE and nothing is written: that is the card's own
// stop criterion — if the mono-net engine cannot hold the bundle on a real case,
// it says so by name and leaves the board untouched. With a negotiating mode
// (WALKAROUND / PUSHSHOVE / IGNORE, C1's own modes) the measure pass is the
// baseline and the write pass is where the negotiation happens, hop by hop; a
// hop that still fails there makes the CALLER roll its transaction back, so no
// half-bundle ever reaches the journal.
//
// AT ARRIVAL the copper written for each net is GLOSSED (pcb/Gloss.h, C2's
// engine): collinear joints merged, bending nodes replaced by their chord when
// the chord keeps clearance. The gloss is measured, so it can only shorten; the
// counters say how much it saved and how often it had to refuse.
//
// AFTER THE WRITE, each net's connection is RE-MEASURED with the ratsnest. A
// lane that is written but does not join its two pads is a drawn line, not a
// route; `edges` going to zero is the proof the copper actually connects.
//
// WHAT THIS DOES NOT DO, named so nobody reads a silence as a feature:
//   * no pin swapping, no meander/length tuning, no differential pairs — each
//     is its own piece of work (and a diff pair is REFUSED here rather than
//     routed as two independent lanes, which is the failure mode R1 describes);
//   * no vias: the whole bundle is laid on ONE layer (a via per net would need
//     a stack decision per lane, not a clearance one);
//   * no arcs, no zones, and the tails from the pads to the corridor are
//     STRAIGHT — the river is the shape the user drew, the tails only reach it;
//   * the guide is not validated against the board outline (no object models
//     the outline; see docs/AGENT.md on `WithinRect`).
namespace viki {
namespace pcb {

struct ActiveRouteOptions {
    std::vector<QString> nets; // the bundle, at least two
    std::vector<Vec2d> guide;  // >= 2 points, the corridor's centre-line, mm
    int layer = 1;             // one copper layer for the whole bundle
    // How the WRITE pass meets copper it does not own (C1's four modes). The
    // MEASURE pass measures in STOP semantics either way: with STOP a blocked
    // hop abandons the bundle before anything is written; with a negotiating
    // mode the measure pass is the baseline and the write pass negotiates.
    ConflictMode mode = ConflictMode::PushShove;
    bool gloss = true;
    double extraGap = 0.0; // mm added between lanes on top of the rules
};

// One net of the bundle, and what happened to it.
struct ActiveRouteNet {
    QString name;
    int lane = -1;       // 0 = leftmost on the guide's first normal
    double offset = 0.0; // mm from the guide's centre-line

    Vec2d start, end; // the two anchors the lane joins (pad centres)
    QString startOn;  // "pad D10.1"
    QString endOn;

    bool widthFound = false;
    double width = 0.0;       // mm, from the Width rule
    QString widthParam;       // PREFEREDWIDTH | MINLIMIT
    QString widthRule;
    QString widthRuleSet;
    double gap = 0.0;         // mm, the clearance asked between lanes
    QString gapRule;          // the Clearance rule that answered
    QString gapRuleSet;

    bool routed = false;      // the WRITE pass laid every hop of this lane
    QString detail;           // why it was skipped or refused
    int segments = 0;
    int corners = 0;
    double length = 0.0;      // mm of copper written, before the gloss
    double glossedLength = 0.0;
    bool connected = false;   // the ratsnest no longer misses this net
    int edgesAfter = -1;      // -1 = not measured
    std::vector<EntityId> ids;
};

// What the bundle's nets already held, measured around the gesture so "before
// and after" is a number and not an impression.
struct BundleStats {
    int nets = 0;
    int tracks = 0;
    int corners = 0;
    double length = 0.0; // mm
};

struct ActiveRouteReport {
    bool ok = false;      // the bundle was measured clean and written
    bool written = false; // at least one segment was laid
    QString error;        // set when nothing could be attempted

    int layer = 0;
    ConflictMode mode = ConflictMode::Stop;
    int netsRequested = 0;
    int netsRouted = 0;
    int netsSkipped = 0; // already complete: nothing to route
    int netsRefused = 0;

    int segments = 0;
    int corners = 0;
    double length = 0.0;        // mm written, all lanes
    double bundleWidth = 0.0;   // mm, from the first lane's outer edge to the last
    double guideLength = 0.0;   // mm
    int measuredHops = 0;       // probe calls of the MEASURE pass
    int refusedHops = 0;        // of those, the ones that answered "too close"

    // The MEASURE pass and the WRITE pass disagreeing is a bug; it is counted.
    int writeRefusals = 0;

    BundleStats before;
    BundleStats after;

    GlossReport gloss;   // summed over the lanes
    bool glossRan = false;

    // The lanes in LANE ORDER (left to right on the guide's first normal).
    std::vector<ActiveRouteNet> laneDetail;
    std::vector<EntityId> created; // every track written, in write order
    QStringList messages;
};

// Routes the bundle inside the OPEN transaction of `doc`. Nothing is committed
// here: the caller's TransactionScope is what makes the whole bundle ONE undo;
// rolling it back after a refusal leaves the board exactly as it was.
ActiveRouteReport activeRoute(Document& doc, const ActiveRouteOptions& options,
                              const NetClassSet& classes, const RuleLibrary& rules,
                              const ClearanceMatrix& matrix);

// Human lines: the corridor and its pitch, one line per lane, then the totals.
QString activeRouteToText(const ActiveRouteReport& r, const QString& source);

// The offset polyline of a guide at distance `d` (mm, positive = left of the
// direction of travel), exposed because the mitre rule is a contract worth
// testing on its own: `ok` false names the vertex whose turn is too sharp for
// the offset asked.
bool offsetGuide(const std::vector<Vec2d>& guide, double d, std::vector<Vec2d>& out,
                 QString& why);

} // namespace pcb
} // namespace viki
