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
//   * no autorouter, no zones or fills (the card says so);
//   * a pad is measured and picked at the size the importer drew (top-layer
//     size): the same declared approximation the DRC carries;
//   * arcs are not generated — a route is straight segments, the 16-segment
//     polyline standing for an arc is the importer's, not the router's;
//   * a via is always a through via spanning the two layers it joins.
//
// ------------------------------------------------------------------ conflicts
//
// Altium's Shift+R cycles how a route MEETS copper it does not own, and
// `Stop` — refuse and write nothing — is what this router did before this card
// existed. It stays the DEFAULT, so an existing script or a muscle memory that
// relied on "refused, nothing written" cannot change behaviour by surprise:
//
//   STOP        the candidate is measured, refused and never written (the
//               historic behaviour, byte for byte);
//   WALKAROUND  the candidate is rerouted around the obstacle: a lateral dogleg
//               (offset run plus two right-angle connectors), each of its
//               sub-segments measured BEFORE anything is written. Nothing that
//               already existed is moved;
//   PUSHSHOVE   an obstacle TRACK is displaced perpendicular to itself, its two
//               ends staying anchored (the ends are re-joined by shoulders), so
//               the copper keeps its two nodes. Accepted only if the probe then
//               passes; otherwise the shove is undone and the refusal is NAMED
//               with the object and the rule, the laid copper intact;
//   CROSS       the hop goes THROUGH the obstruction, by the cheapest measured
//               route that exists — see the block below;
//   IGNORE      the candidate is written in spite of the probe and PCBDRC is
//               expected to name the violation (this is `force` as a mode).
//
// A POUR IS NOT A WALL, IN ANY MODE (PCB-POURS-D). Measured on S5M0PCBA1: since
// PCB-POURS-B a pour is copper for the probe, so the GND fill of the LED corridor
// answered "0.0000 mm to net GND (track/fill)" on every hop, and PUSHSHOVE refused
// it by contract ("a pour is copper, not a track to push") — a route that a single
// track could make (`placeSegment` → carve, PCB-POURS-C) was refused as soon as it
// was part of a bundle. A fill is copper that stops where other copper starts: it is
// CARVED, never displaced, and the same path a single track takes is taken here for
// every mode. A hop whose obstacles are ONLY carveable pours goes straight to that
// path; a hop that also meets a track or a pad keeps its negotiation (and is refused
// by name where a pour is among its obstacles) — carving and pushing in one move is
// not something this router does.
//
// CROSS — franchir, décidé par la mesure (PCB-RT1)
// The other three modes all fail on the same gesture: a hop that must CROSS
// something. WALKAROUND draws ONE dogleg, at the offset the blocking set implies,
// and refuses when that single lateral run happens to land in other copper;
// PUSHSHOVE refuses by name an obstacle that runs ACROSS the candidate (a
// perpendicular displacement can never clear a crossing). Measured on S5M0PCBA1
// (2026-11-30): of the hops the dogleg refuses, only a handful can be cleared by
// a via — the board is dense — so CROSS tries the two routes in the order the
// measurement dictates, and takes the FIRST that every piece of which passes the
// same probe:
//   1. a WIDER DETOUR. The dogleg is re-tried on both sides at growing offsets
//      (1×, 1.5×, 2×, 3×, 4× the envelope the rules imply), never past
//      kWalkaroundLimit. This is what clears most of the real cases: the single
//      offset WALKAROUND picks is often not the one copper leaves free.
//   2. a LAYER CHANGE. When no lateral offset is free, the hop dives through a
//      via just before the obstruction and comes back up just after it, the
//      crossing run laid on another copper layer of the board. That is the
//      gesture a hand makes in Altium (drop a via and continue), automated —
//      and it is why CROSS exists as a mode rather than as a wider WALKAROUND.
// Nothing is written unless EVERY piece of the chosen route has been measured,
// vias included: a crossing that cannot be measured is refused by name (the
// object, the layer, the distance and the rule) and the board is left exactly as
// it was — never half a hop, never a via with no copper on it.
//
// The three modes that act are measured, not promised: `RouteReport` counts what
// each one did (shoved tracks, detours, ignored segments) and the counters are
// asserted in tests/test_pcb_pushshove.cpp. Three limits are declared here
// because a router that hides them is a router that lies:
//   * the shove is MONO-NET and MONO-OBJECT: it displaces straight two-vertex
//     tracks by a perpendicular translation; a pad, a via, a pour or a bend
//     cannot be pushed, and an obstacle that runs ACROSS the candidate cannot be
//     cleared by displacing it (that would need splitting it around the route
//     head) — both are refused by name;
//   * the walkaround is a dogleg, not a contour hugging: it goes round the whole
//     blocking set on the nearer side, and a detour wider than kWalkaroundLimit
//     is refused by name rather than drawn absurdly;
//   * vias are never shoved (a via carries copper on every layer it crosses, so
//     moving it is a stack decision, not a clearance one).
namespace viki {
namespace pcb {

// How a route meets copper of another net. `Stop` is the default and the
// historic behaviour; every other value is a negotiation, and every negotiation
// is measured before it is written.
enum class ConflictMode { Stop, Walkaround, PushShove, Cross, Ignore };

// "STOP" / "WALKAROUND" / "PUSHSHOVE" / "CROSS" / "IGNORE", and the spellings a
// hand types for Altium's own mode list ("PUSH", "SHOVE", "PUSH&SHOVE", "WALK")
// plus the words a hand reaches for when it means "get me across" ("ACROSS",
// "THROUGH", "VIA").
QString conflictModeName(ConflictMode mode);
// Returns false and leaves `out` untouched when the word is not a mode: the
// caller names the refusal, it does not guess.
bool parseConflictMode(const QString& text, ConflictMode& out);
// The cycle Shift+R walks, in the Altium order with CROSS added after
// PushAndShove (so the first two steps a hand has learned do not move):
// Stop → Walkaround → PushAndShove → Cross → Ignore → Stop.
ConflictMode nextConflictMode(ConflictMode mode);
// The widest detour a walkaround will draw, in millimetres. Past it the refusal
// is named instead of the copper being flung across the board.
constexpr double kWalkaroundLimit = 25.0;

// The via a layer change puts down, resolved from the board's RoutingVias rule.
struct ViaStyle {
    bool found = false;
    double diameter = 0.0; // mm, WIDTH
    double hole = 0.0;     // mm, HOLEWIDTH
    // The rule's own DECLARED range for the barrel's width, when it states one
    // (MINWIDTH / MAXWIDTH); 0.0 = the rule says nothing. An instance diameter
    // asked for by the caller is checked against these, so a size the board
    // itself forbids is refused by name instead of written (issue #16).
    double minWidth = 0.0;
    double maxWidth = 0.0;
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

// PCB-UX2 — THE PROPAGATION RULE AT A TRACK END, IN ONE FUNCTION.
//
// Three faces used to answer this question three times — `moveTrackEnd` (the
// typed `PCBTRACKMOVE`), the END gesture and the SEGMENT gesture — with three
// hand-written scans of `drawOrder()`. Two answers that can drift are two bugs
// waiting, and the card that asked for this gesture said so in as many words:
// same rule as `PCBTRACKMOVE`, not a second implementation.
//
// The question: at `node`, which copper of `net` FOLLOWS a move of that node, and
// which of it CANNOT follow (an anchor). Measured on S5M0PCBA1 (1580 track ends):
// 1158 have a straight track of the same net and layer ending there and follow;
// 364 sit on copper that cannot follow. The gesture refuses those by name
// (pcb/Drag.h) instead of tearing the net; the typed command names what it
// leaves.
//
//   followers  straight tracks (2 vertices) of `net` on `layer` with a vertex at
//              `node`, `except` (the moved track itself) excluded;
//   anchors    same-net copper at `node` that cannot follow: a pad or a via
//              (terminals — whatever their layer), an arc / region / fill on
//              `layer`, and any other polyline of the same net touching the node
//              (a track that is not straight, or one passing through).
struct TrackNode {
    Vec2d point;
    std::vector<EntityId> followers;
    std::vector<EntityId> anchors;
};
TrackNode trackNodeAt(const Document& doc, const Vec2d& node, const QString& net, int layer,
                      double tolerance, EntityId except = kInvalidEntityId);

// PCB-UX2 — the tolerance that answers "is this the SAME NODE?", and it is NOT the
// click tolerance.
//
// The two questions were answered with one number, and that is a tear: a press is
// resolved with the canvas's 6 pixels, which at a fitted zoom is ~0.7 mm, and the
// plans then dragged every vertex within 0.7 mm of the pressed end onto the
// pointer — a neighbouring node 0.6 mm away was teleported onto the hand, and the
// route came apart. Measured on S5M0PCBA1 (2026-12-01): with the click tolerance
// the sweep refused 10 of the 340 armable end drags *by tearing them first*; with
// this one, the node is the node.
//
// So: a NODE is the board's own file quantum, one 1/10 000 mil — the very tolerance
// pcb::computeRatsnest and PCBDRC use to say two pieces of copper touch. One
// question, one number, and the same one A1 measures connectivity with.
constexpr double kTrackNodeToleranceMm = kDrcToleranceMm;

// How a refusal NAMES the anchor it cannot carry: "pad D10.1" | "via" | "arc" |
// "region" | "fill" | "track". The caller appends the point, which is the other
// half of the name.
QString anchorObjectName(const Entity& e);

// ------------------------------------------------------------------ writing

struct ViaPlacement {
    bool accepted = false;
    EntityId id = kInvalidEntityId;
    double diameter = 0.0;
    double hole = 0.0;
    // PCB-POURS-D — the barrel landed in a pour of another net and the fill was
    // CARVED around it on every layer the barrel joins. `carvedArea` is the copper
    // that cost, mm².
    bool carved = false;
    double carvedArea = 0.0;
    QString detail; // why it was refused
};

// Puts a through via at `p` joining `fromLayer` and `toLayer`, from a style the
// rules resolved. Refused (nothing written) when the style carries no diameter,
// or when the barrels would break clearance — the same probe as a track.
ViaPlacement placeVia(Document& doc, const Vec2d& p, const QString& net, int fromLayer,
                      int toLayer, const ViaStyle& style, const NetClassSet& classes,
                      const RuleLibrary& rules, const ClearanceMatrix& matrix, bool force);

// The clearance a BARREL of `diameter` at `p` would have on ONE copper layer.
// A via's footprint is a CIRCLE and `probeSegment` measures a capsule, so the
// barrel is probed as the capsule that IS its circle to within a micron: a
// segment 1 µm long at the via diameter — the same rule chain, the same
// distance, and it errs by half a micron on the SAFE side. `placeVia` and
// ActiveRoute's MEASURE pass both read THIS, so a barrel the measure pass
// accepted is a barrel the write pass will place (PCB-M8v).
ClearanceProbe probeVia(const Document& doc, const Vec2d& p, double diameter, const QString& net,
                        int layer, const NetClassSet& classes, const RuleLibrary& rules,
                        const ClearanceMatrix& matrix);

struct SegmentPlacement {
    bool accepted = false;
    EntityId id = kInvalidEntityId;
    ClearanceProbe probe; // measured=false when there was nothing to compare with
    QString detail;       // the refusal, with its numbers
    // The segment crossed a pour of another net and that pour's fill was CARVED to
    // make room (the fill minus the clearance around this track). `detail` names
    // every pour and the mm² it cost — a carve is said, never silent.
    bool carved = false;
    // PCB-POURS-D — the copper the carve actually took out, mm² (summed over the
    // pours it cut). A report can then say what the gesture cost the board instead
    // of only that it "carved".
    double carvedArea = 0.0;
};

// Lays ONE straight track `a`→`b` of `width` on `layer` for `net`, after measuring
// it against the rest of the board. A refused candidate writes NOTHING.
SegmentPlacement placeSegment(Document& doc, const Vec2d& a, const Vec2d& b, double width,
                              const QString& net, int layer, bool force,
                              const NetClassSet& classes, const RuleLibrary& rules,
                              const ClearanceMatrix& matrix);

// One obstacle a shove displaced: what moved, and by how much. The card asks for
// the displacement to be MEASURED, so it is reported rather than assumed.
struct ShoveRecord {
    EntityId id = kInvalidEntityId;
    QString net;
    double delta = 0.0;      // mm, perpendicular displacement of the track
    double before = 0.0;     // mm, the clearance that was too small
    double required = 0.0;   // mm, the clearance the rules asked for
};

// One candidate laid under a conflict mode: the tracks it produced (one, or
// three for a detour), what the mode had to do to make room, and the refusal
// when it could not. `probe` is the measurement of the candidate AS ASKED, so a
// caller can print why the router had to negotiate at all.
struct LaidSegment {
    bool accepted = false;
    std::vector<EntityId> ids;
    ClearanceProbe probe;        // the candidate AS ASKED, before any negotiation
    QString detail;              // the refusal, WITH the object and the rule
    bool shoved = false;
    bool walkedAround = false;
    bool ignored = false;
    // CROSS (PCB-RT1): the hop went THROUGH the obstruction. `crossed` means the
    // crossing run was laid on another copper layer and `viaIds` are the two
    // barrels it hangs on; `crossDetour` means a wider lateral dogleg cleared it
    // and the layer was never changed. Exactly one of the two is set when a
    // crossing was accepted — and every id in `ids`/`viaIds` was measured first.
    bool crossed = false;
    bool crossDetour = false;
    int crossLayer = 0;          // the layer the crossing run was laid on
    std::vector<EntityId> viaIds;
    double length = 0.0;         // mm of copper written (the detour included)
    // PCB-POURS-D — the hop crossed a pour and the fill was carved under it;
    // `carvedArea` is the copper that cost, mm².
    bool carved = false;
    double carvedArea = 0.0;
    // The measurement of the copper that was actually written (the detour's
    // pieces, or the displacement's result). `probe` is what the caller asked
    // for; this is what the board now holds.
    bool marginMeasured = false;
    double margin = 0.0;
    std::vector<ShoveRecord> shoves;
};

// THE one entry point the route gesture uses: lays `a`→`b` under `mode`.
//   Stop        = placeSegment(force=false), unchanged;
//   Ignore      = placeSegment(force=true), counted as ignored;
//   PushShove   = displace the blocking tracks (ends anchored), re-measure, write;
//   Walkaround  = reroute around the blocking set, each piece measured, write.
// Nothing is written unless every piece of the result has been measured against
// the board as it will be. A refusal names the object and the rule and leaves
// the board exactly as it was.
LaidSegment placeSegmentInMode(Document& doc, const Vec2d& a, const Vec2d& b, double width,
                               const QString& net, int layer, ConflictMode mode, bool force,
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
    // How the route meets copper of another net. `Stop` reproduces the historic
    // behaviour exactly; see the block at the top of this file.
    ConflictMode conflict = ConflictMode::Stop;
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

    // What the conflict mode DID, counted so a report can be judged instead of
    // believed. `mode` is the mode the route ran in (Stop when none was asked).
    ConflictMode mode = ConflictMode::Stop;
    int shoved = 0;          // existing tracks displaced out of the way
    int walkarounds = 0;     // candidates rerouted around an obstacle
    int walkaroundSegments = 0; // the extra segments those detours cost
    int ignored = 0;         // segments written by IGNORE in spite of the probe
    // What CROSS did, counted apart so "it crossed" is never confused with "it
    // went round": `crossDetours` are hops a wider dogleg cleared, `crossings`
    // are hops that changed layer, and `crossedVias` is the barrels those cost.
    int crossDetours = 0;
    int crossings = 0;
    int crossedVias = 0;
    // The layer each crossing came back through, in the order they were laid,
    // with the number of vias; the report says WHERE the copper went.
    QStringList crossRoutes; // "1→32 by 2 vias at (.., ..)/(.., ..)"
    // The tracks a shove moved, with the distance each one was displaced: the
    // measure the card asks for ("décalage attendu mesuré").
    std::vector<ShoveRecord> shoves;

    double length = 0.0;  // mm of copper actually written
    double worstMargin = 0.0; // mm, the smallest margin among the segments written
    QString worstMarginNet;
    // The clearance that margin was measured against. A MARGIN says nothing on its
    // own — "closest -0.1016 mm" and PCBDRC's "closest 0.1016 mm" measured the same
    // pair and printed two signs — so the report publishes the DISTANCE the rule
    // asks for next to it, and `worstMargin` stops being read as one (PCB-RT1b).
    double worstMarginRequired = 0.0;
    // PCB-POURS-D — the copper this route wrote crossed pour fill, and that fill was
    // CARVED to the clearance the rules ask for. Counted here so the gesture can say
    // what it cost the board instead of leaving the carve invisible from the CLI
    // (PCB-RT1b: `PCBPOLY SHOW` was identical before and after, so nothing showed it).
    int carvedHops = 0;      // hops of this route whose copper paid a carve
    double carvedArea = 0.0; // mm² of fill removed, summed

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
    // PCB-UX2 — same-net copper sitting on the moved node that could NOT follow
    // (a pad, a via, an arc): named, because that copper is what stays behind.
    QStringList warnings;
};
MoveReport moveTrackEnd(Document& doc, EntityId track, const Vec2d& from, const Vec2d& to,
                        double tolerance, const QString& net, int layer);

QString routeToText(const RouteReport& r, const QString& source);

} // namespace pcb
} // namespace viki
