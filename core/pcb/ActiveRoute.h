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
//   * The bundle is a list of nets. A net whose copper sits in N islands misses
//     N-1 connections, and EVERY ONE of them is a lane: the ratsnest
//     (pcb/Ratsnest.h, A1) has already named each of them, with its two anchors
//     — the pad CENTRES the lane has to join. One lane per connection is what
//     makes a net with three pads routable at all; refusing it, which is what
//     this module did before, left 9 of the 32 nets of S5M0PCBA1 (112 of its 158
//     named pads, 103 of its 126 connections) out of a gesture that had every
//     number it needed. A net that is already complete is SKIPPED and counted.
//   * A net's lanes form a CHAIN: each connection is oriented from the anchor
//     that falls leftmost on the guide's first normal, and the lanes are then
//     ordered by that same coordinate — so island k's lane ends where island
//     k+1's lane begins, and no two tails cross. The ratsnest's own tree is what
//     supplies the connections (it is a spanning tree of the islands); no other
//     topology is opened.
//   * The guide is a polyline in millimetres. It is the corridor's REFERENCE
//     line; each lane is that polyline offset laterally. The offset is
//     SEEDED at the lateral position of the lane's own start anchor and pushed
//     out only as far as the pitch demands, because a centred packing would draw
//     every fan-in tail across its neighbour's pad.
//   * LANE ORDER IS DERIVED, NOT TYPED. The lanes are ordered by where their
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
//     Two links of the SAME net are NOT two lanes to space: they are one copper.
//     Their pitch is zero and they may share the corridor — otherwise a chain
//     that turns a corner would be pushed out of the channel its own pads left
//     free. The rule is authoritative between different nets, which is where a
//     clearance exists at all.
//   * A LANE IS AN OFFSET POLYLINE. Each guide vertex is offset by the mitre of
//     its two segments (cap: a direction change sharper than ~78° is refused by
//     name rather than producing a spike that the probe would then refuse for a
//     misleading reason). Only the STRETCH between the lane's two anchors is
//     kept: a net's chain then runs the corridor piece by piece, island k to
//     island k+1, instead of every link running the whole river.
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
//   * ONE layer change per lane, at a guide vertex the caller names — see the
//     block below. No microvia/blind/buried (the board model has no stack to
//     express them: a via is a through barrel, pcb/Route.h `ViaStyle`), no via
//     tenting, no back-drill;
//   * no arcs, no zones, and the tails from the pads to the corridor are
//     STRAIGHT — the river is the shape the user drew, the tails only reach it;
//   * the guide is not validated against the board outline (no object models
//     the outline; see docs/AGENT.md on `WithinRect`).
//
// THE STACK, PER LANE (PCB-M8v). Measured on S5M0PCBA1 before this card: 22 of
// its 32 nets carry copper on BOTH copper layers (227 tracks on top, 173 on the
// bottom), so a gesture that lays the whole bundle on one layer cannot express
// what the board actually is. `ActiveRouteOptions::stacks` names, per lane, the
// layer the lane changes TO and the guide vertex where it does so (0 = no
// change, which is the historic gesture, byte for byte). At that vertex:
//   * the lane's copper before the vertex is on the bundle's layer, after it on
//     the new one, and ONE through via joins them — resolved from the board's
//     own RoutingVias rule through `resolveRouteStyle`, never a hard-coded
//     diameter;
//   * the barrel is MEASURED before it is written, on BOTH layers it joins, by
//     `pcb::probeVia` — the same chain, the same distance, the same tolerance as
//     the DRC that runs afterwards. A barrel that does not fit is refused BY
//     NAME (the lane, the guide point, the obstacle, both distances) and nothing
//     is written;
//   * THE PITCH AT THE CHANGE IS THE BARREL'S, NOT THE TRACK'S. A 0.7000 mm via
//     is 3.5 times a 0.2000 mm track: where lanes are spaced for their tracks, a
//     bundle that passes anywhere becomes illegal exactly at the vertex where it
//     dives. The distance between two neighbouring lanes is therefore the
//     LARGEST the corridor demands — the track pair's and, at every change point
//     of the two, the barrel's, with the clearance pair (via/via or via/track)
//     asked of the clearance matrix on each layer both lanes share there;
//   * THE MEASUREMENT TRAVERSES THE CHANGE. `pcb/Drc` measures a barrel on every
//     copper layer it joins (M8v), so a via this gesture writes is a via the
//     DRC and the next `probeSegment` see on the bottom too — before this card a
//     1-32 via was only measured on layer 1, which is how a bottom-layer track
//     could sit on a barrel and read clean;
//   * the via is written in the SAME TransactionScope as the segments, so one
//     UNDO takes tracks and barrels back together;
//   * a lane that changes layer is NOT glossed: `pcb/Gloss` merges joints and
//     replaces bending nodes by their chord, and it does not know that a barrel
//     is nailed to one node. The report says so per lane instead of quietly
//     leaving a via hanging off its copper.
//
// THE VIA'S SIZE: THE RULE'S BY DEFAULT, AN INSTANCE SIZE ON REQUEST (issue
// #16). The board this gesture is measured against carries three sizes (0.4064
// mm x49, 0.5000 mm x36, 0.6000 mm x28) while its own RoutingVias rule states one
// (0.7000 mm), so 113 of its 113 barrels differ from the rule: with the rule
// alone an existing board cannot be REPRODUCED, only re-drawn to the board's
// stated size. `CHANGE … VIA <mm>` therefore lets a caller name one lane's
// barrel, and the rule stays what a caller who names nothing gets — option 1 is
// not replaced, it is the default. The instance size is checked against the
// board's OWN RoutingVias range (MINWIDTH / MAXWIDTH) and against the rule's
// HOLEWIDTH (a barrel needs a wall), and a size that fails is refused BY NAME
// before anything is written. The DRILL is still the rule's HOLEWIDTH: the board
// model carries no hole on a via at all (measured: none of the 113 imported
// barrels exposes one), so only the diameter is an instance number.
namespace viki {
namespace pcb {

// One LANE's stack: the layer it changes to, and where. A bundle with no stack
// at all is the historic gesture — every lane on `ActiveRouteOptions::layer`,
// no via — so a caller who types nothing gets exactly what it got before.
//
// `net` scopes the stack to one net of the bundle (empty = every net) and
// `connection` to one link of that net's chain (0 = every lane of the net), so
// "the third link of NetX dives" and "everything dives" are both spellable. When
// two stacks match one lane equally well, the LAST one given wins: a later
// clause overrides an earlier one, which is what a caller expects.
struct LaneStack {
    QString net;        // the net whose lanes this stack covers; empty = every net
    int connection = 0; // 1-based place in that net's chain; 0 = every lane of it
    int to = 0;         // the copper layer after the change; 0 = no change at all
    int changeAt = -1;  // 0-based guide vertex where the layer changes and the via
                        // is placed (the guide's points, duplicates removed)
    // THIS lane's barrel diameter, mm (issue #16). 0 = the board's RoutingVias
    // rule decides, which is the historic behaviour; a value > 0 is an INSTANCE
    // size, for reproducing a board whose own barrels differ from its rule. It is
    // checked against the rule's MINWIDTH/MAXWIDTH and its HOLEWIDTH and refused
    // by name when the board does not allow it.
    double viaDiameter = 0.0;
};

struct ActiveRouteOptions {
    std::vector<QString> nets; // the bundle, at least one net (two lanes minimum)
    std::vector<Vec2d> guide;  // >= 2 points, the corridor's centre-line, mm
    int layer = 1;             // the copper layer the bundle starts on
    // PCB-M8v — per lane, where (and to which layer) it changes. Empty = the
    // whole bundle stays on `layer`, which is the behaviour every earlier caller
    // and every earlier script depends on.
    std::vector<LaneStack> stacks;
    // An INSTANCE via diameter for the WHOLE bundle, mm: 0 = the board's
    // RoutingVias rule decides (the default), > 0 = every barrel of every stack
    // is this wide unless its own LaneStack names one. The grammar's face of this
    // is `CHANGE <net|*> <layer> VIA <mm> AT <point>`, per lane (issue #16).
    double viaDiameter = 0.0;
    // How the WRITE pass meets copper it does not own (C1's five modes, RT1's
    // CROSS included). The
    // MEASURE pass measures in STOP semantics either way: with STOP a blocked
    // hop abandons the bundle before anything is written; with a negotiating
    // mode the measure pass is the baseline and the write pass negotiates.
    ConflictMode mode = ConflictMode::PushShove;
    bool gloss = true;
    double extraGap = 0.0; // mm added between lanes on top of the rules
};

// One LANE of the bundle — that is, one CONNECTION — and what happened to it.
// A net whose copper sits in N islands contributes N-1 lanes, all carrying the
// same name and a different `connection`.
struct ActiveRouteNet {
    QString name;
    int lane = -1;       // 0 = leftmost on the guide's first normal
    double offset = 0.0; // mm from the guide's centre-line

    int connection = 0;  // 1-based, this lane's place in its net's chain
    int connections = 0; // how many connections the net needed (its islands - 1)
    int islands = 0;     // how many copper islands the net was found in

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

    // PCB-M8v — THE LANE'S STACK. `layer` is where it starts (the bundle's own
    // layer), `changeLayer` where it goes (0 = no change), `changeAt` the 1-based
    // guide point it changes at (0 = none). `vias` is 1 when the barrel was
    // placed; the style it was resolved from is carried so the report can say
    // WHICH rule sized it instead of only how wide it is.
    int layer = 0;
    int changeLayer = 0;
    int changeAt = 0;
    Vec2d viaAt;
    int vias = 0;
    double viaDiameter = 0.0; // mm, the barrel's WIDTH — the rule's, or the one asked for
    double viaHole = 0.0;     // mm, HOLEWIDTH (always the rule's: the model has no per-via hole)
    QString viaRule;
    QString viaRuleSet;
    // WHERE the diameter came from: "the RoutingVias rule" (nothing was asked for)
    // or "CHANGE VIA" (an instance size). Printed, so a reproduced size is
    // distinguishable from a rule-resolved one at a glance.
    QString viaSizeSource;
    std::vector<EntityId> viaIds;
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

    // The LANES: one per connection. `netsRouted` counts nets whose every lane
    // was laid; these two count the connections themselves.
    int connections = 0;
    int connectionsRouted = 0;

    int segments = 0;
    int corners = 0;
    double length = 0.0;        // mm written, all lanes
    double bundleWidth = 0.0;   // mm, from the first lane's outer edge to the last
    double guideLength = 0.0;   // mm
    int measuredHops = 0;       // probe calls of the MEASURE pass
    int refusedHops = 0;        // of those, the ones that answered "too close"
    // PCB-POURS-D — of the hops that answered "too close", the ones whose obstacle is
    // only a POUR: those are not refusals, they are hops the write pass CARVES (the
    // fill stops at the clearance the rules ask, exactly as it does under one track).
    // Counted in the MEASURE pass so the report can say how much of the corridor is
    // a carve before anything is written.
    int pourHops = 0;
    // The barrels: how many were measured BEFORE anything was written, how many
    // of those did not fit (a named refusal, nothing written), and how many were
    // actually placed. `vias` == the number of lanes that asked for a change.
    int measuredVias = 0;
    int refusedVias = 0;
    int vias = 0;
    // PCB-POURS-D — the barrels (and the carveable hops above) will be CARVED, not
    // refused: a pour is copper that stops where other copper starts, so a barrel
    // landing in one cuts the fill at the clearance the rules ask.
    int pourVias = 0;

    // PCB-POURS-D — what the WRITE pass actually carved: how many hops and barrels
    // cut a fill, and how much copper that took off the board (mm²). A carve that is
    // not counted is a carve nobody can audit, and the card that asked for it asked
    // for the COST of that copper, not just for the route to go through.
    int carveHops = 0;
    int carveVias = 0;
    double carvedArea = 0.0;
    int glossSkipped = 0; // lanes left unglossed because a barrel is nailed to a node

    // The MEASURE pass and the WRITE pass disagreeing is a bug; it is counted.
    int writeRefusals = 0;

    BundleStats before;
    BundleStats after;

    GlossReport gloss;   // summed over the lanes
    bool glossRan = false;

    // The lanes in LANE ORDER (left to right on the guide's first normal).
    std::vector<ActiveRouteNet> laneDetail;
    std::vector<EntityId> created; // every track written, in write order
    std::vector<EntityId> viasCreated; // every barrel written, in write order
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
