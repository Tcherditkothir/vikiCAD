#pragma once

#include <map>
#include <memory>
#include <vector>

#include <QString>

#include "doc/Document.h"

// THE connection rule of a schematic, in one place (S2 semantics, S3.2 uses the
// same code to CONSTRUCT). Nothing here writes to a document: this is a pure
// reading of the geometry plus the `sch.*` tags the Altium importer writes in
// `extra()` — `sch.role`, `sch.tipx/tipy`, `sch.connx/conny`, `sch.pin*`,
// `sch.comp`.
//
// Rules (Altium's, measured on the reference sheets in S1):
//  * a wire is one conductor: all its vertices are the same node;
//  * two conductors are joined when one has an ENDPOINT on the other (wire
//    vertex or pin tip) — coincidence, kCoincidentTol;
//  * an endpoint landing inside another wire's segment also joins (T);
//  * two segments crossing with no junction do NOT join;
//  * a junction joins every conductor passing through it, interiors included;
//  * a net label / power port / port names the node at its anchor, and names
//    join nodes: labels and ports by name, power ports globally by name;
//  * a bus is drawn like a wire but carries members, not a net: it is counted,
//    never used as a conductor (member expansion is S4's).
//
// The netlist (sch/Netlist) and the wiring editor (sch/Wiring) both consume
// this type, so the editor cannot build a document the netlist reads
// differently — there is one rule, not two.
namespace viki {
namespace sch {

// ---------------------------------------------------------------- tolerances

// Two tolerances, and they never meet:
//  * kCoincidentTol — the NETLIST's: closer than this and two points are the
//    same node (geometry coincidence).
//  * kSnapTol — the EDITOR's: a point given within this of an electrical target
//    is MOVED onto that target before being stored. A snapped vertex is an
//    EXACT coincidence, so the tighter netlist tolerance is never what decides
//    whether a wire connects. 0.1 mm is the magnetisation of the S3.0 spec.
constexpr double kCoincidentTol = 1e-6;
constexpr double kSnapTol = 0.1;

// Radius of the junction dot, as the Altium importer draws it.
constexpr double kJunctionRadius = 0.45;

bool samePoint(const Vec2d& a, const Vec2d& b, double tol = kCoincidentTol);

// Parameter of the projection of p on segment [a,b], clamped to [0,1]; `dist`
// receives the distance from p to the segment, `segLen` the segment's length.
double projectOnSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b,
                        double* dist, double* segLen);

// One conductor: a wire polyline (every vertex is the same node) or a pin
// (body end, electrical tip). A pin carries its own identity because a pin
// flattened out of a block reference has no document entity to read later.
struct Conductor {
    EntityId id = kInvalidEntityId;
    bool pin = false;
    std::vector<Vec2d> pts;
    QString designator;
    QString pinnumber;
    QString pinname;
    QString sheet; // instance label, filled in by the project netlist (S3.4)
    double dx = 0.0; // instance translation applied to pts; messages subtract it
};

// A named connection point: net label (kind 0), power port (1), hierarchical
// port (2). `cands` lists the anchor candidates, best first (a port's body has
// two ends and Altium anchors at either).
//
// `key` is the JOIN KEY, when it differs from the name: the project netlist
// (S3.4) gives a hierarchical entry and the child port it names the same key,
// scoped to the sheet instance, so two instances of one child sheet never join
// through a shared port name. Empty key = join by name, which is the flat rule.
struct Anchor {
    std::vector<Vec2d> cands;
    QString name;
    QString key;
    QString sheet; // instance label, for messages
    double dx = 0.0; // instance translation applied to cands; messages subtract it
    int kind = 0;
    QString spelled; // "net label" / "power port" / "port" for messages
};

struct ComponentAcc {
    QString value;
    QString footprint;
    QString libref;
    int pinCount = 0;
    bool seen = false;
};

// Object counts, straight off the same walk: the netlist's stats are these.
struct ConnectivityCounts {
    int entities = 0;
    int wires = 0;
    int buses = 0;
    int busEntries = 0;
    int junctions = 0;
    int labels = 0;
    int powerPorts = 0;
    int ports = 0;
    int noErc = 0;
    int symbols = 0;     // block references carrying typed pins (SYMBOL inserts)
    int symbolPins = 0;  // pins flattened out of those blocks
    int pins = 0;
    int pinsWithComponent = 0;
    // Hierarchy (S3.4): sheet symbols and their entries seen on this document,
    // and — filled by the project netlist — how many sheet instances the whole
    // project resolved to.
    int sheetSymbols = 0;
    int sheetEntries = 0;
    int sheetInstances = 0;
};

struct ConductorSet {
    std::vector<Conductor> conductors; // wires + pins; buses are excluded
    std::vector<Vec2d> junctions;
    std::vector<Anchor> anchors;
    std::map<QString, ComponentAcc> components;
    ConnectivityCounts counts;
    // Keeps the flattened symbol-pin clones alive for as long as the set.
    std::vector<std::unique_ptr<Entity>> keepAlive;
};

// Reads `doc` once: every conductor, junction, named anchor and component.
// Symbol pins are flattened through their insert transform, exactly as the
// renderer expands the block.
ConductorSet gatherConductors(const Document& doc);

// Indices of conductors with a CONNECTION POINT exactly at p (a wire vertex or
// a pin tip; a pin's body end never connects).
std::vector<int> conductorsAt(const ConductorSet& set, const Vec2d& p);

// Indices of wires whose segment contains p strictly between its ends.
std::vector<int> wiresThrough(const ConductorSet& set, const Vec2d& p);

} // namespace sch
} // namespace viki
