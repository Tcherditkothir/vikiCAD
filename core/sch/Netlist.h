#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "sch/Geometry.h"

// Electrical connectivity for schematic documents (socle A, S2).
//
// The schema stays a plain vikiCAD 2D document: wires, pins, junctions, labels,
// power ports and ports are ordinary entities carrying the semantic tags the
// Altium importer already writes in `extra()` (`sch.role`, `sch.tipx/tipy`,
// `sch.connx/conny`, `sch.pin*`, `sch.comp`). Connectivity is therefore
// RECOMPUTED ON DEMAND — nothing is cached in the document, nothing can go
// stale after an edit.
//
// Rules (Altium's, measured on the reference sheets):
//  * a wire is one conductor: all its vertices are the same node;
//  * two conductors are joined when one has an ENDPOINT exactly on the other
//    (wire vertex or pin tip) — coincidence, tolerance 1e-6 mm;
//  * an endpoint landing inside another wire's segment also joins (T);
//  * two segments crossing with no junction do NOT join;
//  * a junction (RECORD=29) joins every conductor passing through it, including
//    segments it lies inside;
//  * a net label / power port / port names the node at its anchor, and names
//    join nodes: net labels and hierarchical ports by name, power ports
//    globally by name;
//  * buses and bus entries are counted and reported but NOT expanded into
//    members (deferred to the export step: a bus carries no net by itself).
namespace viki {
namespace sch {

struct NetPin {
    QString designator;
    QString pin;   // pin number as drawn in the sheet ("1", "A3", "GND")
    QString name;  // pin name ("VCC", "RESET")
    EntityId entity = kInvalidEntityId;
    QString sheet; // sheet label of the pin's instance; empty on a single sheet
};

struct NetEntry {
    QString name;
    QString kind;  // "power" | "port" | "label" | "auto"
    QStringList labels;
    QStringList sheets; // sheets the net is drawn on (project netlist only)
    std::vector<NetPin> pins;
    // The WIRE entities of this net, in draw order. The netlist itself does not
    // need them (it is a bill of material for the electrical truth), but a
    // SELECTION does: "everything on 3V3" has to reach the copper, and the
    // union-find above is the only thing that knows which conductor is on which
    // node. Filled by netlistFromSet; empty on a net that is only a name.
    std::vector<EntityId> wires;
};

struct OrphanPin {
    QString designator;
    QString pin;
    QString name;
    Vec2d tip;
    QString sheet;
};

struct ComponentRec {
    QString designator;
    QString value;
    QString footprint;
    QString libref;
    int pins = 0;
};

struct BomLine {
    int qty = 0;
    QString value;
    QString footprint;
    QString libref; // the symbol/library part — two parts sharing a value are two lines
    QStringList refs;
};

struct NetlistStats {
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
    int components = 0;
    int nets = 0;
    int namedNets = 0;
    // Hierarchy (S3.4): how many sheet instances were resolved, how many sheet
    // symbols / hierarchical entries were on them. 1 and 0 on a flat drawing.
    int sheets = 1;
    int sheetSymbols = 0;
    int sheetEntries = 0;
};

struct Netlist {
    NetlistStats stats;
    std::vector<ComponentRec> components;
    std::vector<NetEntry> nets;
    std::vector<OrphanPin> orphans;
    std::vector<BomLine> bom;
    QStringList sheets;   // sheet labels, root first (project netlist only)
    QStringList warnings;
};

// Builds the netlist of `doc`. Pure function: the document is not modified.
Netlist buildNetlist(const Document& doc);

// The same builder over an already-gathered set. This is the seam the project
// netlist (sch/Hierarchy) uses: it assembles ONE ConductorSet out of every
// sheet instance — each translated so two sheets cannot meet by accident — and
// hands it here, so a hierarchical project and a flat sheet are read by exactly
// the same union-find and the same naming rules. `Anchor::key`, when set,
// replaces the name in the "names join nodes" pass, which is how a hierarchical
// entry joins only its own child port and not every port of that name.
Netlist netlistFromSet(ConductorSet& set);

// Machine twin: {"units":"mm","stats":{...},"components":[...],"nets":[...],
// "orphan_pins":[...],"bom":[...],"warnings":[...]}.
QJsonObject netlistToJson(const Netlist& nl);

// Human/CLI view: one line per net, one per orphan pin, one per BOM line.
QString netlistToText(const Netlist& nl);

// Just the BOM (quantity / value / footprint / refs).
QString bomToText(const Netlist& nl);

} // namespace sch
} // namespace viki
