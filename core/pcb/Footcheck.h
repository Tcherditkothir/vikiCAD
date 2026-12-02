#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "pcb/Footprint3d.h"
#include "pcb/FootprintLib.h"

// FOOTCHECK — VALIDATE A FOOTPRINT BEFORE IT ENTERS A BOARD (card LIB-6).
//
// A library that applies no rule to its OWN footprints manufactures wrong
// boards in series: pads closer than the clearance the board will require, a
// hole wider than its pad, no courtyard, pin 1 missing or doubled, a declared
// height that the 3D body contradicts. This file is the CONTROL, not a
// finishing detail, and it states five checks by name — each with its own
// verdict, its own counters and its own lines:
//
//   clearance  every pair of pads of DIFFERENT nets, on a shared copper layer,
//              measured boundary to boundary against the clearance the board
//              would require. A footprint library states no nets, so EVERY PAD
//              IS ITS OWN NET: the most demanding reading, and the one the card
//              asks for.
//   hole       a pad's drill must fit inside its copper: fail when
//              `hole > padDiameter - margin`. `padDiameter` is the largest
//              circle the drawn pad contains (min of its two sides) and the
//              margin is 0 unless the caller states one, so a pad smaller than
//              its own hole is an ERROR, exactly as the card says. A NON-PLATED
//              hole (card LIB-9, `pcb.plated = "0"`) is NOT judged by this rule:
//              a bare mounting hole has no copper ring, so there is no ring of
//              which to ask that it fit — the check says so by name, and a
//              footprint whose holes are all bare reports `n/a`, never `pass`.
//   courtyard  present (w > 0 and h > 0) and CONTAINING every pad. WHERE the
//              rectangle sits comes from the block's own min corner when it
//              states one (both import bridges write it, card LIB-6); a block
//              that states only w/h — the two shipped footprints, and every .vkd
//              written before this card — is taken as CENTRED ON THE ANCHOR, and
//              the report says which of the two it did instead of pretending.
//   pad1       pad '1' present EXACTLY ONCE (zero and two are both failures).
//   height     the declared height against the 3D body's measured Z extent,
//              when the footprint states a model that resolves. A stated model
//              that does NOT resolve is NOT JUDGED, with the reason named: the
//              declared height cannot be confronted, and the refusal of a bad
//              reference is FOOTPRINT3D's job (it refuses by name). Counting it
//              as a fail would refuse every library whose model paths state a
//              ${VARIABLE} this build does not resolve — measured 2026-12-01 on
//              a KiCad pin header, which is a good footprint.
//
// WHAT THIS FILE DOES NOT DO, deliberately:
//   * it does not load a 3D file (pcb/Footprint3d.h does that, and it brings
//     OCCT into the translation unit): the measurement is INJECTED as a
//     `FootcheckModel`, so the checker is pure and a unit test can state the
//     body's height without writing a STEP;
//   * it does not resolve a design rule: the clearance threshold arrives
//     resolved, WITH ITS PROVENANCE (`FootcheckOptions::clearanceSource`). The
//     COMMAND resolves it through the board's own chain
//     (pcb::requiredClearance — the engine PCBDRC uses), so the control reads
//     the rules and never softens them;
//   * it does not repair anything: every finding names the footprint, the pad,
//     the measured value and the threshold, and nothing is "OK" at the top
//     while a check below it failed.
//
// REPRODUCIBLE BY CONSTRUCTION: the checks always come in the same order
// (FootcheckId), the pads in the library's own order (designator, numeric
// first — pcb::FootprintLib), the pairs in a fixed nested loop and the findings
// in measurement order. Two runs print the same lines in the same order.
namespace viki {
namespace pcb {

// The check's measurement tolerance, in millimetres: 1 nm. Only two things use
// it — a courtyard edge a pad touches exactly (SOT23's own courtyard is exactly
// its pads' extent) and the comparison of two doubles that came from the same
// arithmetic. It is NOT the clearance rule's tolerance: that one belongs to
// pcb::kDrcToleranceMm and is applied by the board's DRC, not here.
inline constexpr double kFootcheckToleranceMm = 1e-6;

enum class FootcheckId {
    Clearance = 0,
    Hole = 1,
    Courtyard = 2,
    Pad1 = 3,
    Height = 4,
};

// "clearance" | "hole" | "courtyard" | "pad1" | "height"
QString footcheckIdToken(FootcheckId id);

enum class FootcheckVerdict {
    Pass = 0,
    Fail = 1,
    // The check had nothing to measure, or no threshold to judge with. It is
    // NOT a pass, and the report counts it separately so an accepted footprint
    // still says which checks were not judged.
    NotJudged = 2,
};

// "pass" | "FAIL" | "n/a"
QString footcheckVerdictToken(FootcheckVerdict v);

// ONE failure, with the numbers the card demands.
struct FootcheckFinding {
    FootcheckId check = FootcheckId::Clearance;
    QString pads;       // "1/2" for a pair, "3" for one pad, "" otherwise
    double measured = 0.0;
    double threshold = 0.0;
    QString detail;     // the whole sentence, units and provenance included
};

struct FootcheckCheck {
    FootcheckId id = FootcheckId::Clearance;
    FootcheckVerdict verdict = FootcheckVerdict::NotJudged;
    int measured = 0;  // subjects this check actually measured
    int failures = 0;
    // The line a PASSING or NOT-JUDGED check prints. A failing check prints its
    // findings instead, one line each.
    QString summary;
    std::vector<FootcheckFinding> findings;
};

// The 3D measurement, injected. `Measured` is the model's Z extent in the
// footprint's frame (placement applied) — the number pcb::loadFootprintModel
// already produces; `Failed` is a reference that is stated and does not
// resolve, with its named reason.
struct FootcheckModel {
    enum class State { NotStated = 0, Measured = 1, Failed = 2 };
    State state = State::NotStated;
    double heightMm = 0.0;
    double toleranceMm = kModelHeightToleranceMm;
    QString path;
    QString error;
};

struct FootcheckOptions {
    // The clearance every pad pair is measured against, ALREADY RESOLVED, with
    // the sentence that says where the number came from. `haveClearance ==
    // false` makes the check NOT JUDGED: a control that does not know its
    // threshold must say so rather than pass.
    bool haveClearance = false;
    double clearanceMm = 0.0;
    QString clearanceSource; // "rule 'Clearance 1' of set 'altium-import'" | "CLEARANCE 0.2 mm (the command line)" | ...
    // Fail when a hole is wider than the pad's inscribed circle minus this
    // margin. 0 = "the hole must merely fit inside the copper".
    double holeMarginMm = 0.0;
};

struct FootcheckReport {
    QString name;
    QString file;
    bool loaded = true;   // false = the .vkd could not be read (library mode)
    QString error;        // the named reason when !loaded
    int pads = 0;
    double declaredHeightMm = 0.0;
    double courtyardW = 0.0;
    double courtyardH = 0.0;
    double courtyardX = 0.0;      // the min corner, when the block states it
    double courtyardY = 0.0;
    bool courtyardOrigin = false; // false = the check assumed it centred

    // Always ALL five checks, in FootcheckId order — a report that omits a
    // check would be the "global OK" this card forbids.
    std::vector<FootcheckCheck> checks;

    int passed() const;
    int failed() const;
    int notJudged() const;
    int failures() const;
    bool accepted() const { return loaded && failures() == 0; }
};

// The five checks over one loaded footprint. Pure: nothing is loaded, nothing
// is written.
FootcheckReport checkFootprint(const FootprintDefinition& def, const FootcheckOptions& options,
                               const FootcheckModel& model);

// One check of a report by id (null when the report was not loaded).
const FootcheckCheck* footcheckCheck(const FootcheckReport& report, FootcheckId id);

// The human report: one header line with the per-verdict counters, one line per
// check, then one line per failure. Deterministic.
QString footcheckToText(const FootcheckReport& report);

// The aggregate line a LIBRARY-wide run prints after the per-footprint blocks:
// "FOOTCHECK: 4 footprint(s) — 3 accepted, 1 REFUSED — 20 check(s): 14 passed,
// 5 failed, 1 not judged".
QString footcheckAggregateText(const std::vector<FootcheckReport>& reports);

} // namespace pcb
} // namespace viki
