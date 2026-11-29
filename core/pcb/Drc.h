#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/DesignRules.h"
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
//   * pads are measured at the size the importer drew (the top-layer size), so a
//     pad whose per-layer size table differs from its top size is measured at
//     the top size — the count of such pads is reported;
//   * pad holes are not modelled, so hole-to-copper clearance is not checked;
//   * arcs are 16-segment polylines (the importer's own approximation);
//   * copper pours (regions / polygons) are drawn as OUTLINES only, so they are
//     NOT part of the clearance check — the report says how many were skipped;
//   * distances are measured between object BOUNDARIES, so a track running
//     fully inside a pad of another net reads as its distance to the boundary
//     rather than as a short (a short of that shape does not exist on either
//     reference board, and is reported as a limitation, not as a pass).
namespace viki {
namespace pcb {

struct DrcViolation {
    QString check; // "width" | "clearance"
    QString rule;  // the rule that was applied
    QString netA;
    QString netB; // empty for a width violation
    int layer = 0;
    double measured = 0.0; // mm
    double required = 0.0; // mm (lower bound for width, gap for clearance)
    double limit = 0.0;    // width only: the MAXLIMIT when upper-bound
    bool upper = false;    // width only: the measured value is above MAXLIMIT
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
    int poursSkipped = 0; // regions/polygons: outline only, not measured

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

// The S6 entry point, kept as it was: the flat set is lifted into one applied
// rule set, and the report carries no set label (callers of this overload saw
// none). Same numbers as before.
DrcReport runDrc(const Document& doc, const NetClassSet& classes, const DesignRuleSet& rules);

// Human report (counters first, then every violation by name).
QString drcToText(const DrcReport& r, const QString& source);

} // namespace pcb
} // namespace viki
