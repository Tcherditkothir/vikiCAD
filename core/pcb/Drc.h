#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/DesignRules.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// Minimal design-rule check, wired to the rules the board itself declares.
//
// This is the smallest chain that PROVES the model end to end: net → net class
// → rule scope → rule → measurement against the drawing. Two checks only:
//
//   WIDTH      every track and arc on a copper layer must lie inside the
//              [MINLIMIT, MAXLIMIT] of the Width rule that resolves for its net
//              (both limits are lengths: they are compared in millimetres);
//   CLEARANCE  every pair of copper objects of DIFFERENT nets on a common
//              copper layer must be at least the GAP of the Clearance rule that
//              resolves for the pair.
//
// Everything else in the rule set (via style, plane connect, silk, mask, hole
// size, ...) is read and resolvable but NOT checked here — this card proves the
// chain, it does not open the full DRC.
//
// Geometry is the drawing's, with its declared approximations, and the report
// names every gap rather than burying it:
//   * a pad is measured with the copper of the LAYER CONSIDERED: its drawn size
//     unless it carries a per-layer table (pcb/PadStack.h, M9), in which case the
//     layer's entry is used — the count of pads with a table and the count of
//     pairs measured that way are both reported, so a board with tables and a
//     zero on the second says "dead path", not "clean board";
//   * a pad's plane connection (antipad / thermal relief) is STORED and REPORTED
//     but not measured: the plane's copper is a pour, this DRC reads pours as
//     outlines, and a distance to a shape that is not modelled would be invented;
//   * pad holes are not modelled, so hole-to-copper clearance is not checked;
//   * arcs are 16-segment polylines (the importer's own approximation);
//   * POURS ARE COPPER (PCB-POURS-B, t_a1f0727d). A `region` / `region_hole` is
//     the fill the file states — its ring is the exact place the copper stops —
//     so it is measured like any other copper object, on its BOUNDARY. The
//     counters say how many were measured and how many pairs they took part in
//     (a board with pours and a zero on the second is a dead path, not a clean
//     board), and a pour that carries no net or sits off the copper layers is
//     counted as NOT measured rather than dropped in silence;
//   * distances are measured between object BOUNDARIES, so a track running
//     fully inside a pad of another net reads as its distance to the boundary
//     rather than as a short (a short of that shape does not exist on either
//     reference board, and is reported as a limitation, not as a pass). The
//     same limitation is what a pour inherits: measuring a pour's boundary does
//     NOT see an object lying entirely INSIDE that pour of another net — that
//     object is a short, and a boundary distance cannot express it.
namespace viki {
namespace pcb {

// THE DRC'S OWN MEASUREMENT TOLERANCE, in millimetres. It is ONE FILE UNIT
// (1/10 000 mil): every coordinate the file holds is a multiple of it, so a
// route the file's own grid can express cannot land closer to a rule than this
// without being a real breach. The check compares `d < gap - kDrcToleranceMm`,
// and every guardrail that PREDICTS this check (the routing probe, the gloss,
// the active route) must compare with the SAME constant: a stricter guardrail
// refuses copper the check would accept, and on a board poured exactly on its
// rule that means refusing every route — measured 2026-11-30 (PCB-POURS-B),
// where two guardrails carried 1e-6 while the check carried 2.54e-5.
constexpr double kDrcToleranceMm = 2.54e-5;

struct DrcViolation {
    QString check; // "width" | "clearance"
    // PCB-B2 (M10) — WHICH objects the violation is about. A list of violations
    // that cannot point at the copper is a list you read and then go hunting;
    // with the ids the panel selects and centres the offending object, which is
    // half of what the practitioner asked for. `idB` is the second object of a
    // clearance pair, invalid for a width violation.
    EntityId idA = kInvalidEntityId;
    EntityId idB = kInvalidEntityId;
    QString rule;  // the rule that was applied (empty when the matrix answered)
    QString ruleSet; // the set that rule came from, empty on the S6 overload
    QString netA;
    QString netB; // empty for a width violation
    int layer = 0;
    double measured = 0.0; // mm
    double required = 0.0; // mm (lower bound for width, gap for clearance)
    double limit = 0.0;    // width only: the MAXLIMIT when upper-bound
    bool upper = false;    // width only: the measured value is above MAXLIMIT
    // clearance only: WHICH PAIR of object types triggered it ("pad/track"), so a
    // violation names its cause and not just a distance, and where the required
    // distance came from ("matrix" when no rule answered).
    QString pair;
    bool fromMatrix = false;
    // width only: the lower bound was stated on the SCHEMATIC side (a directive
    // carried by the project document, pcb/Constraints.h), not by a board rule.
    bool fromSchema = false;
    QString schemaOrigin; // "schematic directive on net +3V3 (entity 42)"
    QString detail;
};

struct DrcReport {
    // width
    int widthObjects = 0; // tracks + arcs on copper that carry a net
    int widthChecked = 0; // those a Width rule resolved for
    int widthViolations = 0;
    double narrowestTrack = 0.0; // mm, 0 when nothing was measured
    QString widthRule;
    QString widthRuleSet; // the rule set it came from, empty on the S6 overload

    // clearance
    int clearanceObjects = 0;  // pads + vias + tracks + arcs + fills measured
    int clearancePairs = 0;    // pairs of different nets compared
    int clearanceViolations = 0;
    double minClearance = 0.0; // mm
    QString minClearanceNets;
    int minClearanceLayer = 0;
    QString clearanceRule;
    QString clearanceRuleSet;
    // POURS ARE COPPER (PCB-POURS-B). `poursMeasured` counts the `region` /
    // `region_hole` objects that entered the clearance check (a pour with a net,
    // on a copper layer), `pourPairs` the pairs at least one pour took part in —
    // the second is what separates "measured and clean" from "measured nothing".
    // `poursSkipped` counts the pours that could NOT be measured: no net, or off
    // the copper layers (Regions6 records on the mechanical layers). Before this
    // card every pour landed there; the report said so, but the board was never
    // measured.
    int poursMeasured = 0;
    int pourPairs = 0;
    int poursSkipped = 0;
    // The clearance matrix (pcb/ClearanceMatrix.h) is the LAST link of the
    // resolution chain: these counters say how often it had to speak, so a
    // matrix that never applies is visible as a zero and not as a silent pass.
    int matrixPairs = 0;   // pairs whose required distance came from the matrix
    int matrixConflicts = 0; // pairs the matrix could not decide (two entries tied)
    QString minClearancePair; // "pad/track", the pair of the closest measured pair

    // M9 — PER-LAYER PAD COPPER (pcb/PadStack.h). `padsWithStack` counts the pads
    // carrying a table, `clearancePerLayer` the pairs that were measured with the
    // copper of the layer considered instead of the drawn size. A board with
    // tables and a zero on the second is a dead path, not a clean board: that is
    // why both are reported. `planePads` counts the pads declaring an antipad or a
    // thermal relief — stored, reported, and NOT measured (see the header).
    int padsWithStack = 0;
    int clearancePerLayer = 0;
    int planePads = 0;
    // A VIA is a plated barrel: it carries copper on EVERY copper layer it joins
    // (`pcb.via_layers`, "1-32"), not only on the one it is drawn from. This
    // counts the barrels measured that way. Before PCB-M8v a 1-32 via was
    // invisible to the check on layer 32, so a track on the bottom could sit on
    // a barrel and read "clean" — the count is how a board proves the path is
    // open instead of assuming it.
    int viaLayers = 0;

    // Schematic-stated constraints (pcb/Constraints.h): how many objects were
    // measured against a value that came from the SCHEMATIC side, and how many
    // subjects the schematic and the board disagreed about (each named once).
    int widthFromSchema = 0;
    int constraintConflicts = 0;

    // rule resolution health — a rule that could not be applied is named
    int ambiguousRules = 0;
    int excludedRules = 0;
    QStringList warnings;

    std::vector<DrcViolation> violations; // capped at 20
    int violationsNotListed = 0;
    int totalViolations() const { return widthViolations + clearanceViolations; }
};

// Runs the two checks over a rule library: resolution is the library's
// two-phase one (pcb/RuleSets.h), so the set a rule comes from is reported
// alongside the rule. Pure function: the document is only read.
DrcReport runDrc(const Document& doc, const NetClassSet& classes, const RuleLibrary& rules);

// The same run, with a CLEARANCE MATRIX as the last link of the chain: a pair
// that no Clearance rule answers (either because no rule resolved, or because
// the rule that did declares no distance) is measured against the matrix and
// says so. A pair a rule answered is NEVER re-answered by the matrix, which is
// why passing one cannot move a measurement on a board that carries its own
// clearance rule.
DrcReport runDrc(const Document& doc, const NetClassSet& classes, const RuleLibrary& rules,
                 const ClearanceMatrix& matrix);

// The S6 entry point, kept as it was: the flat set is lifted into one applied
// rule set, and the report carries no set label (callers of this overload saw
// none). Same numbers as before.
DrcReport runDrc(const Document& doc, const NetClassSet& classes, const DesignRuleSet& rules);

// Human report (counters first, then every violation by name).
QString drcToText(const DrcReport& r, const QString& source);

// --------------------------------------------------------------- guardrail
//
// The gloss (pcb/Gloss.h) is allowed to move copper only if PCBDRC would still
// pass. `probeSegment` answers the ONE question that guardrail needs — how much
// clearance a CANDIDATE straight segment would have against the rest of the
// board — and it answers it with the same chain as PCBDRC (Clearance rule →
// set priority → clearance matrix) and the same distance measure (boundaries at
// the drawn width, layer sets with multi-layer pads expanded). A candidate the
// probe passes therefore cannot create a violation `runDrc` would report.
//
// Nothing is mutated: the candidate is a shape, not an entity. `measured` is
// false when the probe had nothing to compare against (no other copper object
// on a shared layer), which is NOT a pass — the caller decides.
struct ClearanceProbe {
    bool measured = false;
    double margin = 0.0;   // mm: smallest (distance - required); negative = violation
    QString netB;        // the copper object the margin came from
    QString pair;        // "track/pad": which pair of object types
    QString roleB;       // that object's role: "region"/"region_hole" IS a pour
    QString labelB;      // "pour Z1" / "pad D10.1"
    double distance = 0.0; // mm, boundary to boundary
    double required = 0.0; // mm
    int layer = 0;
};

ClearanceProbe probeSegment(const Document& doc, const Vec2d& a, const Vec2d& b, double width,
                            const QString& net, int layer, const NetClassSet& classes,
                            const RuleLibrary& rules, const ClearanceMatrix& matrix);

// PCB-M8v — THE BARREL IS A DISK, SO IT IS MEASURED AS ONE. A via used to be
// probed as a one-micron capsule of the via's diameter: exact alongside, but it
// errs by half a micron at the capsule's ENDS, which is enough to refuse a via
// placed exactly at the clearance the rules ask — precisely where a bundle's
// pitch puts its barrels. A circle has no such ambiguity: one point, one radius.
ClearanceProbe probeDisk(const Document& doc, const Vec2d& p, double diameter, const QString& net,
                         int layer, const NetClassSet& classes, const RuleLibrary& rules,
                         const ClearanceMatrix& matrix);

// One copper object a candidate segment would break clearance against, WITH its
// EntityId. `probeSegment` answers "how much, against which net" and stops
// there; a router that has to MOVE the obstacle (push-and-shove) needs to know
// WHICH entity it is, and a walkaround needs its geometry. Same chain, same
// distance, same rule as the probe: same-net copper is not a clearance question
// and never lands here.
struct BlockingCopper {
    EntityId id = kInvalidEntityId;
    QString net;
    QString role;   // pad | via | track | arc | fill | region | region_hole
    QString label;  // "pad D10.1" / "track" / "pour Z1" / "pour hole Z1"
    QString pair;   // "track/pad"
    double distance = 0.0; // mm, boundary to boundary
    double required = 0.0; // mm the rules ask for
    double margin = 0.0;   // distance - required, negative = it is in the way
    int layer = 0;
    bool circle = false;
    double radius = 0.0;
    std::vector<Vec2d> points; // circle: the centre; else the object's polyline
};

// Every object the candidate `a`→`b` would break clearance against, worst first.
// Pure: the document is only read, nothing is moved.
std::vector<BlockingCopper> blockingCopper(const Document& doc, const Vec2d& a, const Vec2d& b,
                                           double width, const QString& net, int layer,
                                           const NetClassSet& classes,
                                           const RuleLibrary& rules,
                                           const ClearanceMatrix& matrix);

// The same enumeration for a BARREL (PCB-POURS-D): `probeDisk` answers "how much,
// against which net" and stops there, and a caller that has to decide whether the
// disk may be CARVED into a pour needs to know every object it would break
// clearance against, by id — not just the closest one. The candidate is a disk of
// `diameter`, whose role is `via` (the clearance matrix has a pair for it). Same
// chain, same distance, same rule as `probeDisk`: same-net copper never lands here.
std::vector<BlockingCopper> blockingDisk(const Document& doc, const Vec2d& p, double diameter,
                                         const QString& net, int layer,
                                         const NetClassSet& classes, const RuleLibrary& rules,
                                         const ClearanceMatrix& matrix);

// THE CLEARANCE CHAIN, ASKED FOR ONE PAIR — the same resolution PCBDRC performs
// (Clearance rule → set priority → clearance matrix), returned as a value so a
// caller that has to DRAW copper against that distance (PCB-A4's polygon fill)
// consults the chain instead of re-deriving it. `answered` is false when neither
// a rule nor the matrix states a distance for the pair: that is NOT a zero, it is
// "nobody answered", and the caller must say so rather than measure with 0.
struct ClearanceRequirement {
    bool answered = false;
    bool fromMatrix = false;
    bool conflict = false; // two matrix entries tied: no distance, and it is named
    double mm = 0.0;
    QString rule;    // the Clearance rule that won (empty when the matrix answered)
    QString ruleSet; // the set that rule came from
    QString pair;    // "region/pad": which pair of object types was asked about
};

// `roleA` / `roleB` are the pcb.role tokens of the two objects ("pad", "track",
// "via", "fill", "region", "arc"); `layer` is the layer the pair would be
// measured on (an Altium layer number).
ClearanceRequirement requiredClearance(const NetClassSet& classes, const RuleLibrary& rules,
                                       const ClearanceMatrix& matrix, const QString& netA,
                                       const QString& roleA, const QString& netB,
                                       const QString& roleB, int layer);

// One line for a report: "0.2032 mm by rule 'Clearance 1' of set 'altium-import'"
// or "no Clearance rule and no matrix entry answered".
QString clearanceRequirementText(const ClearanceRequirement& r);

} // namespace pcb
} // namespace viki
