#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "sch/Netlist.h"

// Connectivity of an imported Altium PCB, and its cross-check against the
// schematic netlist.
//
// The board already KNOWS its connectivity: a .PcbDoc names every net in
// Nets6 and gives every pad and every copper object that net's index. So — as
// for the schematic, where connectivity is recomputed from geometry and the
// `sch.*` tags — nothing is cached here: `buildConnectivity()` reads the
// `pcb.*` tags the importer writes on each entity (`pcb.role`, `pcb.comp`,
// `pcb.pad`, `pcb.net`) and rebuilds the nets on demand. The document stays a
// plain 2D drawing.
//
// The two sides are then compared as SETS OF PADS (designator.pad), which is
// the only thing both a .SchDoc and a .PcbDoc really state:
//   * a net present on both sides with the same pad set — agrees;
//   * a net present on one side only — named, never averaged;
//   * a net present on both sides whose pad sets differ — with the members in
//     excess and the members missing.
// Two normalisations are applied and are part of the contract:
//   * designators are compared upper-cased (the schematic and the board can
//     disagree on hyphen vs underscore — that shows up as a divergence rather
//     than being hidden);
//   * pad / pin numbers are compared with leading zeros stripped: the board
//     writes pad "01" where the symbol writes pin "1".
// A name mismatch with an IDENTICAL pad set is reported as a RENAME: that is
// what the S5M0 boards do (Altium names a board net after its first pad,
// "NetC102_1", while the schematic calls the same copper "NetC7"), and burying
// it in the "different nets" count would make the report unreadable.
namespace viki {
namespace pcb {

struct PadRef {
    QString designator;
    QString pad;
    bool operator<(const PadRef& o) const
    {
        return designator == o.designator ? pad < o.pad : designator < o.designator;
    }
    bool operator==(const PadRef& o) const
    {
        return designator == o.designator && pad == o.pad;
    }
};

struct NetNode {
    QString name;
    std::vector<PadRef> pads;
    int tracks = 0;
    int arcs = 0;
    int vias = 0;
    int fills = 0;
    int regions = 0;
    int copper() const { return tracks + arcs + vias + fills + regions; }
};

struct Connectivity {
    int entities = 0;      // entities carrying a pcb.* role
    int pads = 0;
    int padsWithoutNet = 0;
    int copperObjects = 0; // copper objects carrying a net
    int copperWithoutNet = 0;
    std::vector<NetNode> nets; // sorted by name, pads sorted; nets.size() is the count
    QStringList warnings;
};

// Rebuilds net -> pads plus the copper count per net from the `pcb.*` tags.
// Pure function: the document is not modified.
Connectivity buildConnectivity(const Document& doc);

// Human/CLI twin of NETLIST for a board (same shape as the schematic report).
QString connectivityToText(const Connectivity& c, const QString& source);
QJsonObject connectivityToJson(const Connectivity& c);

// ---------------------------------------------------------------- cross-check

struct NetMismatch {
    QString net;
    QStringList missingOnPcb; // in the schematic, not on the board
    QStringList missingOnSch; // on the board, not in the schematic
};

struct RenamedNet {
    QString pcbNet;
    QString schNet;
    int pads = 0;
};

struct CrossReport {
    int schNets = 0;
    int schNamedNets = 0;
    int pcbNets = 0;

    int bothByName = 0;    // names present in both netlists
    int identical = 0;     // same name AND same pads
    int differing = 0;     // same name, pads differ
    int pcbOnlyByName = 0; // names only the board has
    int schOnlyByName = 0; // names only the schematic has

    int renamed = 0;        // different name, identical pads
    int pcbOnly = 0;        // board nets left unexplained
    int schOnly = 0;        // schematic nets left unexplained

    int padsOnlyOnPcb = 0; // pads no schematic net claims
    int padsOnlyOnSch = 0; // pads no board net claims

    std::vector<NetMismatch> mismatches;
    std::vector<RenamedNet> renames;
    QStringList pcbOnlyList;
    QStringList schOnlyList;
    QStringList padsOnlyOnPcbList;
    QStringList padsOnlyOnSchList;
    QStringList warnings;
};

// Compares a schematic netlist with a board connectivity. Pad sets are the
// evidence; names are only a hint (see the file comment).
CrossReport crossCheck(const sch::Netlist& sch, const Connectivity& pcb);

// Human report: counters, then every divergent net BY NAME with the members in
// excess and missing, then the renames, then the unexplained nets.
QString crossToText(const CrossReport& r, const QString& schLabel, const QString& pcbLabel);

} // namespace pcb
} // namespace viki
