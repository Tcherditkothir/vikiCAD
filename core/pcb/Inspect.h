#pragma once

#include <vector>

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "geom/BBox2d.h"

// E2 — INSPECTION of a board object, net or component, from the model alone.
//
// The canvas and the Properties dock must say the same thing, and a headless
// agent must be able to read exactly what the dock shows. So the inspection
// lives here, once: the dock renders these fields as rows, PCBINSPECT prints
// them as lines, and `query ui` hands the rows back as JSON.
//
// THE ADDRESSED UNIVERSE IS STILL THE ENTITY TABLE (M4's rule). A net is not an
// entity and neither is a component: they are VIEWS over the entities that
// carry `pcb.net` / `pcb.comp`, and every membership number below is counted
// from those tags — nothing is inferred from geometry and nothing is invented.
//
// The component's FOOTPRINT is the one thing the entity tags do not carry: the
// .PcbDoc says it in its Components6 records (PATTERN), so the importer stores
// the table on the document (Document::pcbComponents, meta "pcb_components").
// A document saved before that table existed reports the footprint as unknown
// rather than guessing it from the pad shapes.
namespace viki {
namespace pcb {

// True when any entity carries a `pcb.*` tag — i.e. this document is a board,
// not a sketch. Cheap enough to call from a mouse-move handler.
bool isBoard(const Document& doc);

// ---------------------------------------------------------------- one object

struct ObjectInfo {
    EntityId id = kInvalidEntityId;
    bool valid = false;
    QString type;      // Entity::typeName()
    QString role;      // pcb.role ("pad", "track", "via", "text", ...)
    QString layerName; // the layer the entity is drawn on
    QString net;       // pcb.net ("" = the file's "no net")
    QString component; // pcb.comp
    QString pad;       // pcb.pad
    QString text;      // pcb.text (the word a silkscreen record carries)
    int layerNumber = -1; // pcb.layer — the Altium layer number, -1 when absent
    int layerRank = 0;    // the layer's paint rank (also the pick priority)
    BBox2d bounds;
    // The raw tags, verbatim, minus the reserved entity keys: what the panel
    // shows as read-only fields.
    QJsonObject tags;

    // "pad 1 · PCB_Multi · net GND · C101" — the status-bar line.
    QString summary() const;
    QString boundsText() const;
};

ObjectInfo inspectObject(const Document& doc, EntityId id);

// ------------------------------------------------------------------- one net

struct NetInfo {
    QString name;
    bool valid = false;
    int pads = 0;
    int tracks = 0;
    int arcs = 0;
    int vias = 0;
    int fills = 0;
    int regions = 0;
    int copper() const { return tracks + arcs + vias + fills + regions; }
    QStringList padRefs;       // "C101.1", sorted
    // The objects ON the net — the same set QUERY InNet('…') addresses: pads and
    // copper (pad/track/arc/via/fill/region). A `region_hole` or a silkscreen
    // designator carries pcb.net in the file but is NOT an object on the net
    // (query/Query.cpp states that rule; this keeps the inspector and the filter
    // engine answering the same thing).
    std::vector<EntityId> ids;
    int tagged = 0; // every entity carrying the tag, holes and texts included

    QString summary() const; // "47 pad(s) · 63 copper object(s) (t0 a0 v49 f0 r14)"
};

// Members and counts come from pcb::buildConnectivity (the same numbers NETLIST
// PCB prints); the ids come from the tags. An unknown net is valid=false with
// the known net names left to the caller's message.
NetInfo inspectNet(const Document& doc, const QString& name);
QStringList netNames(const Document& doc);

// ------------------------------------------------------------- one component

struct ComponentInfo {
    QString designator;
    bool valid = false;
    QString footprint;   // PATTERN from Components6; "" when the document has no table
    QString layer;       // the footprint layer's NAME
    int altiumLayer = -1;
    double x = 0.0;
    double y = 0.0;
    double rotationDeg = 0.0;
    QStringList padNames;  // "1", "A4", ...
    QStringList nets;      // distinct nets of its pads, sorted
    std::vector<EntityId> ids; // every entity carrying this pcb.comp

    QString summary() const; // "C101 · 0603 · PCB_Cu_Top · 2 pad(s)"
};

ComponentInfo inspectComponent(const Document& doc, const QString& designator);
QStringList componentDesignators(const Document& doc);

// --------------------------------------------------------------- serializers

// Human lines, one field per line — what PCBINSPECT prints and what a proof
// quotes.
QStringList inspectToText(const ObjectInfo& o);
QStringList inspectToText(const NetInfo& n);
QStringList inspectToText(const ComponentInfo& c);

QJsonObject inspectToJson(const ObjectInfo& o);
QJsonObject inspectToJson(const NetInfo& n);
QJsonObject inspectToJson(const ComponentInfo& c);

} // namespace pcb
} // namespace viki
