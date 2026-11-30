#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"

// PCB-A1 — THE RATSNEST: the connections the board still MISSES.
//
// Everything else in the PCB editor shows what is already there. This module
// shows what is not: for every net, the copper objects that carry it are grouped
// by what already TOUCHES (pads, tracks, arcs, vias, fills, pours), and each pair
// of groups that still has to be joined becomes ONE edge, drawn between the two
// closest points of the two groups' copper centre-lines.
//
// THE CONNECTION RULE, stated rather than implied (it is the S5 model, completed
// with geometry):
//   * two objects of the SAME net are connected when their copper overlaps or
//     touches on a common copper layer — measured with the board's own file
//     quantum (2.54e-5 mm, one 1/10 000 mil unit, the same tolerance the DRC uses
//     to compare a measurement with a rule);
//   * a copper object's shape is the one the importer drew: a circle is a disk,
//     a stroked polyline is its centre-line plus half its width (a track), a
//     CLOSED stroke of width 0 (pad outline, fill, pour outline) is a FILLED
//     polygon — so a track ending INSIDE a pad is connected, which a
//     boundary-to-boundary distance alone would miss (the DRC names that as its
//     own limitation; here it would be a wrong ratsnest);
//   * a pad, a via and a multi-layer pad occupy the copper layers the file gives
//     them: a pad on layer 74 (`PCB_Multi`) and a via sit on EVERY copper layer
//     the board uses, a track only on its own;
//   * a POUR is its outline area. Its holes are drawn as their own rings but the
//     importer cannot express a thermal spoke (the spokes are part of the pour's
//     own geometry in Altium, not separate tracks), so honouring the holes would
//     report every thermally-relieved GND pad as unrouted. The holes are
//     therefore ignored, the number of pads that are connected to their net ONLY
//     through a pour is COUNTED and reported (`padsThroughPour`), and the
//     approximation is named in `warnings` — never left silent.
//
// ORDER IS PART OF THE CONTRACT. The result is stable under any permutation of
// the entity table: objects are ordered by a canonical key built from role, label
// and coordinates (never from the entity id), the minimum spanning tree breaks
// ties on that same order, and `digest` hashes the edge list with fixed
// six-decimal coordinates. Two runs on the same board — or on the same board
// rebuilt in another order — produce the same digest. The entity ids are carried
// in the report for the canvas and for a proof, but they never enter the digest.
namespace viki {
namespace pcb {

// One end of a ratsnest edge: a POINT on copper, and the object it belongs to.
struct RatsnestAnchor {
    Vec2d pos;
    EntityId id = kInvalidEntityId;
    QString label;   // "pad D10.1" | "track" | "arc" | "via" | "fill" | "region"
    QString role;    // the pcb.role verbatim
    int layer = 0;   // the Altium layer code the copper was drawn on
};

struct RatsnestEdge {
    QString net;
    RatsnestAnchor a;
    RatsnestAnchor b;
    double length = 0.0; // mm, centre-line to centre-line
    int layer = 0;       // the common copper layer the connection is on; 0 = through
};

struct RatsnestNet {
    QString name;
    int objects = 0; // copper objects on the net that the computation saw
    int groups = 0;  // islands already joined by copper; 0 when the net has no copper
    int edges = 0;   // groups - 1 when groups > 1, else 0
    bool complete() const { return edges == 0; }
    std::vector<RatsnestEdge> edgesDetail;
};

struct RatsnestReport {
    int nets = 0;           // nets that carry copper
    int incompleteNets = 0; // nets still needing at least one connection
    int groups = 0;         // islands over all nets
    int edges = 0;          // edges over all nets: what the canvas paints
    int objects = 0;        // copper objects considered
    int multiLayerPads = 0; // pads on layer 74, expanded to every copper layer
    int padsThroughPour = 0; // pads whose only connection to their net is a pour
    QString digest;          // "sha256:<64 hex>" over the canonical edge list
    std::vector<RatsnestNet> netsDetail; // nets with edges first? no: by name, all
    QStringList warnings;
};

// The whole board. `netFilter` empty = every net; a name restricts the work to
// that net (the report then carries that one net even when it is complete).
RatsnestReport computeRatsnest(const Document& doc, const QString& netFilter = QString());

// Human lines: counters, digest, then NET <name> groups/edges and one line per
// edge with both ends, the length and the layer — exactly what the canvas paints.
QString ratsnestToText(const RatsnestReport& r, const QString& source,
                       const QString& netFilter = QString());

// Machine twin (IPC / `query`), same numbers.
QJsonObject ratsnestToJson(const RatsnestReport& r, const QString& netFilter = QString());

// A stable colour for a net, used by the canvas: the hue is a hash of the net
// name (never a stored table), the saturation/value are fixed so the thin lines
// stay readable over copper on any theme.
uint32_t ratsnestColor(const QString& net);

} // namespace pcb
} // namespace viki
