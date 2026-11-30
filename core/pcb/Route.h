#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/Drc.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// E3 — the ROUTING gesture, reduced to what is indispensable: lay a track, and
// edit what is already laid.
//
// Everything here is a PURE function of the document plus the board's own design
// model (NetClass + DesignRule), except the two `place*` calls, which write and
// then read back what they wrote. The caller owns the transaction: one
// TransactionScope around a whole gesture makes the gesture ONE undo — a route of
// three segments costs exactly one Ctrl+Z, which is what a hand-drawn route has
// to cost.
//
// NO VALUE IS HARD-CODED. Three numbers drive a route and all three are ASKED
// FOR, by net and layer, through the same chain PCBDRC uses (rule scope → applied
// rule set priority → rule parameter → clearance matrix):
//
//   WIDTH  the Width rule's PREFEREDWIDTH (Altium's own spelling, with the
//          American PREFERREDWIDTH accepted too). A board that states no
//          preferred width gets its MINLIMIT, and the report SAYS which
//          parameter answered — it never falls back to "the last width used",
//          which is what makes a route follow the rules instead of the habit.
//   CORNER the RoutingCorners rule's CORNERSTYLE ("45-Degree" / "90-Degree") is
//          the default angle mode; the caller can force one, and the report names
//          where the default came from.
//   VIA    the RoutingVias rule's WIDTH (outer diameter) and HOLEWIDTH (drill).
//          A via is put down at a layer change from that rule; there is no
//          default diameter anywhere in this file.
//
// A CANDIDATE SEGMENT IS MEASURED BEFORE IT IS WRITTEN, by `pcb::probeSegment`
// (pcb/Drc.h) — the same rule chain, the same distance, the same tolerance as the
// DRC that runs afterwards. A segment that would break clearance is REFUSED with
// its numbers (distance, required gap, the net it came too close to), and nothing
// is written: "signalé avant validation" is a mutation that does not happen, not
// a warning after the fact. `force` exists because the DRC has to be provable: it
// writes the segment anyway and says, in the report, that the violation is now
// the DRC's to name.
//
// WHAT THIS DOES NOT DO, named rather than hidden:
//   * no push-and-shove, no autorouter, no zones or fills (the card says so);
//   * a pad is measured and picked at the size the importer drew (top-layer
//     size): the same declared approximation the DRC carries;
//   * arcs are not generated — a route is straight segments, the 16-segment
//     polyline standing for an arc is the importer's, not the router's;
//   * a via is always a through via spanning the two layers it joins.
namespace viki {
namespace pcb {

// The via a layer change puts down, resolved from the board's RoutingVias rule.
struct ViaStyle {
    bool found = false;
    double diameter = 0.0; // mm, WIDTH
    double hole = 0.0;     // mm, HOLEWIDTH
    QString style;         // VIASTYLE as written ("Through Hole")
    QString rule;          // the rule that answered
    QString ruleSet;       // and the set it came from
    QString detail;        // "RoutingVias WIDTH 27.5591mil, HOLEWIDTH 11.811mil"
    QStringList warnings;
};

// What a route on (net, layer) will use, and WHY.
struct RouteStyle {
    QString net;
    int layer = 0;

    bool widthFound = false;
    double width = 0.0;     // mm
    QString widthParam;    // "PREFEREDWIDTH" | "MINLIMIT" | "MINLAYER1WIDTH"
    QString widthRule;
    QString widthRuleSet;
    bool widthFromSchema = false; // a schematic directive supplied the bound
    QString widthDetail;
    // The Width rule's own range, so an explicit override can be judged.
    double minWidth = 0.0;
    double maxWidth = 0.0;

    int cornerAngle = 45;      // the default the gesture uses
    QString cornerStyle;       // CORNERSTYLE as written
    QString cornerRule;
    QString cornerDetail;

    ViaStyle via;
    QStringList warnings;
};

// Resolves width / corner / via for (net, layer) through the board's rule chain.
// Pure: the document is only read.
RouteStyle resolveRouteStyle(const Document& doc, const NetClassSet& classes,
                             const RuleLibrary& rules, const QString& net, int layer);

// The 45°/90° elbow that turns a hop into legal segments. Returns the points
// AFTER `from` (the last one is `to`, possibly preceded by a corner).
//   angle 45 — a 45° run of min(|dx|,|dy|), then the axis remainder;
//   angle 90 — one axis-aligned corner when both components are non-zero;
//   any other value — straight, no corner.
std::vector<Vec2d> elbow(const Vec2d& from, const Vec2d& to, int angle);

// What sits under a point: a pad (circle or closed outline), a via, or the body
// of a track of the given width. Used to ADOPT the net and layer of the object
// the gesture started on — a route that starts on a pad is on that pad's net, and
// nobody typed a net name. Pads win over vias, vias over tracks; among equals the
// smallest footprint wins (a track body is not a pour). `tolerance` is the pick
// tolerance in mm (the canvas passes its 6-pixel equivalent).
struct CopperPick {
    bool found = false;
    EntityId id = kInvalidEntityId;
    QString role;   // pad | via | track | arc
    QString net;
    int layer = 0;  // the object's pcb.layer
    QString label;  // "pad D10.1" / "track" / "via"
};
CopperPick copperAt(const Document& doc, const Vec2d& p, double tolerance);

// ------------------------------------------------------------------ writing

struct ViaPlacement {
    bool accepted = false;
    EntityId id = kInvalidEntityId;
    double diameter = 0.0;
    double hole = 0.0;
    QString detail; // why it was refused
};

// Puts a through via at `p` joining `fromLayer` and `toLayer`, from a style the
// rules resolved. Refused (nothing written) when the style carries no diameter,
// or when the barrels would break clearance — the same probe as a track.
ViaPlacement placeVia(Document& doc, const Vec2d& p, const QString& net, int fromLayer,
                      int toLayer, const ViaStyle& style, const NetClassSet& classes,
                      const RuleLibrary& rules, const ClearanceMatrix& matrix, bool force);

struct SegmentPlacement {
    bool accepted = false;
    EntityId id = kInvalidEntityId;
    ClearanceProbe probe; // measured=false when there was nothing to compare with
    QString detail;       // the refusal, with its numbers
};

// Lays ONE straight track `a`→`b` of `width` on `layer` for `net`, after measuring
// it against the rest of the board. A refused candidate writes NOTHING.
SegmentPlacement placeSegment(Document& doc, const Vec2d& a, const Vec2d& b, double width,
                              const QString& net, int layer, bool force,
                              const NetClassSet& classes, const RuleLibrary& rules,
                              const ClearanceMatrix& matrix);

// ------------------------------------------------------------------ the gesture

struct RoutePoint {
    Vec2d pos;
    int layer = 0; // 0 = the route's current layer; a different value = a via here
};

struct RouteRequest {
    QString net;          // empty = adopt the net of the object under points[0]
    int layer = 1;        // Altium layer number the route starts on
    int angle = 0;        // 0 = the board's RoutingCorners rule; else 45 / 90
    double width = 0.0;   // 0 = the rules resolve it; > 0 = an explicit override
    bool force = false;   // write segments the probe refused (the DRC will name them)
    std::vector<RoutePoint> points;
};

struct RouteReport {
    bool ok = false;
    QString error;        // set when nothing could be attempted
    QString net;
    QString netOrigin;    // "named by the caller" | "adopted from pad D10.1"

    int layer = 0;
    double width = 0.0;
    QString widthParam;
    QString widthRule;
    QString widthRuleSet;
    int angle = 45;
    QString angleOrigin;

    double viaDiameter = 0.0;
    double viaHole = 0.0;
    QString viaRule;

    int hops = 0;         // requested points - 1
    int segments = 0;     // straight tracks actually written
    int corners = 0;      // elbows the angle mode inserted
    int vias = 0;
    int refused = 0;      // segments the clearance probe refused
    int forced = 0;       // segments written in spite of the probe
    int widthRefusals = 0;

    double length = 0.0;  // mm of copper actually written
    double worstMargin = 0.0; // mm, the smallest margin among the segments written
    QString worstMarginNet;

    bool startsOnPad = false;
    bool endsOnPad = false;
    QString startsOn;  // "pad D10.1 (NetD10_1)"
    QString endsOn;

    std::vector<EntityId> created;      // tracks, in the order they were laid
    std::vector<EntityId> viasCreated;
    QStringList messages;               // refusals and notes, in order
};

// Traces `req` inside the OPEN transaction of `doc`. Nothing is committed here:
// the caller's TransactionScope is what makes the whole route one undo.
RouteReport traceRoute(Document& doc, const RouteRequest& req, const NetClassSet& classes,
                        const RuleLibrary& rules, const ClearanceMatrix& matrix);

// Deletes copper of a net (or just the given tracks), inside the caller's
// transaction. `wholeNet` widens the scope from `ids` to every track, arc and via
// of that net. Returns the ids removed.
struct DeleteReport {
    int requested = 0;
    int removed = 0;
    int vias = 0;
    QString net;
    std::vector<EntityId> ids;
    QStringList warnings;
};
DeleteReport deleteCopper(Document& doc, const std::vector<EntityId>& ids, const QString& net,
                           bool wholeNet);

// Moves one end of a track and drags the tracks, arcs and vias that END there of
// the same net and layer — "déplacer une piste et ses extrémités". Pure geometry
// (no probe): the caller wraps it in a transaction and runs PCBDRC after, which is
// what the card asks a move to be answerable to.
struct MoveReport {
    bool ok = false;
    QString error;
    Vec2d from, to;
    int moved = 0;       // tracks whose endpoint moved
    int dragged = 0;     // neighbours dragged along, `moved` included
    std::vector<EntityId> ids;
};
MoveReport moveTrackEnd(Document& doc, EntityId track, const Vec2d& from, const Vec2d& to,
                        double tolerance, const QString& net, int layer);

QString routeToText(const RouteReport& r, const QString& source);

} // namespace pcb
} // namespace viki
