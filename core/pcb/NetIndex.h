#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <map>
#include <vector>

#include "doc/Document.h"
#include "geom/BBox2d.h"

// PCB-B2 / M10 — THE CONNECTIVITY INDEX, and whether it can stay LIVE.
//
// The practitioner's first remaining gap: « "Où passe NET13" = des dizaines de
// fois par jour ». A board already knows its connectivity — every pad and every
// copper object carries `pcb.net` — so the question is not "compute it", it is
// "answer it in a tree, instantly, and still be right after the next route".
//
// This file is that answer, and it is the SAME answer PCBINSPECT NET gives:
// the membership rule (which roles are objects ON a net) and the counting rule
// (a pour's holes and silkscreen are tagged but are not copper) are copied from
// pcb/Connectivity.cpp deliberately, and the test compares the two EXHAUSTIVELY
// on every net of the two reference boards rather than on a sample.
//
// THE LIVE HALF. `sync()` brings the index up to date with a document by asking
// it what changed (Document::entityChangesSince) and patching only those
// entities — no rescan. When the document cannot answer (a revision older than
// its capped log, or a first build), `sync()` falls back to a full rebuild and
// SAYS SO in `lastUpdateRescan`. Both costs are measured in microseconds and
// kept, so the report about « le vif » is a number, not an opinion.
namespace viki {
namespace pcb {

// One object ON a net, as the panel lists it and as a cross-probe addresses it.
struct NetObjectRef {
    EntityId id = kInvalidEntityId;
    QString role;  // pad | track | arc | via | fill | region
    QString layer; // the layer's name ("" when the entity has no layer row)
    int layerNumber = -1; // pcb.layer — the Altium layer number
    QString pad;       // pad only: its pad number
    QString component; // pad only: its designator
    BBox2d bounds;
};

struct NetIndexEntry {
    QString name;
    int pads = 0;
    int tracks = 0;
    int arcs = 0;
    int vias = 0;
    int fills = 0;
    int regions = 0;
    int tagged = 0; // every entity carrying pcb.net, holes and silk included
    int copper() const { return tracks + arcs + vias + fills + regions; }
    QStringList padRefs;    // "C101.1", sorted the way Connectivity sorts pads
    QStringList components; // distinct designators with a pad on this net
    std::vector<NetObjectRef> objects; // ascending id (stable across paths)
};

struct ComponentIndexEntry {
    QString designator;
    QStringList pads; // sorted
    QStringList nets; // distinct nets of its pads, sorted (case-insensitive)
    std::vector<EntityId> ids; // every entity carrying this pcb.comp, ascending id
};

class NetIndex {
public:
    // Full build from the document (the reference path; the test compares it
    // to PCBINSPECT NET net by net).
    void rebuild(const Document& doc);

    // Brings the index up to date. Returns true when the delta path was used
    // (no rescan), false when a full rebuild was needed. Both are timed.
    bool sync(const Document& doc);

    bool built() const { return m_built; }
    uint64_t revision() const { return m_revision; }

    // --- queries (the tree the panel draws and the commands print)
    const std::vector<NetIndexEntry>& nets() const;      // Connectivity's order
    const std::vector<ComponentIndexEntry>& components() const;
    const NetIndexEntry* net(const QString& name) const;
    QString netOf(EntityId id) const;                  // "" = on no net
    QStringList netsOfComponent(const QString& designator) const;
    const ComponentIndexEntry* component(const QString& designator) const;
    QStringList netNames() const;                      // display order
    QStringList componentDesignators() const;
    std::vector<NetObjectRef> objectsOfNet(const QString& name) const;

    // --- counters (the same shape buildConnectivity reports)
    int entities = 0;
    int pads = 0;
    int padsWithoutNet = 0;
    int copperObjects = 0;
    int copperWithoutNet = 0;
    int unknownRoles = 0;

    // --- proof material
    // sha256 over every net (name, counters, pad refs, object ids) and every
    // component (designator, pads, nets, ids), in the index's own order.
    QString digest() const;
    QJsonObject toJson() const;

    // The last sync's cost. `lastUpdateRescan` says which path answered.
    // `lastSyncMicros` is the cost of the last CALL (a no-op call is ~0), while
    // the lastUpdate* trio describes the last call that actually MOVED something:
    // a panel that repaints without a mutation must not overwrite the proof with
    // a zero.
    qint64 lastSyncMicros = 0;
    qint64 lastUpdateMicros = 0;
    int lastUpdateTouched = 0; // entities re-read by the delta path
    bool lastUpdateRescan = false;
    qint64 lastRebuildMicros = 0; // the cost of a full build, for the report

private:
    // What the index remembers about one entity, so a delta can UNDO its
    // contribution without looking at the old document.
    struct Member {
        QString net;       // pcb.net at the time of the last read ("" = none)
        QString role;      // pcb.role
        QString pad;       // raw pcb.pad (component entry bookkeeping)
        QString padRef;    // the normalised "C101.1" text this entity added
        QString component; // pcb.comp
        int category = -1; // 0 pad, 1 track, 2 arc, 3 via, 4 fill, 5 region
        bool isPad = false;
        bool textOrHole = false;     // tagged, never copper, never an object
        bool copper = false;         // counted in copperObjects
        bool copperWithoutNet = false;
        bool onNetObject = false;    // listed in the net's object vector
        bool unknownOnNet = false;   // unknown role that still creates the net row
    };

    void readEntity(const Document& doc, EntityId id);
    void dropEntity(EntityId id);
    void ensureOrders() const;
    NetIndexEntry& entryFor(const QString& net);

    std::map<QString, NetIndexEntry> m_nets;             // ordered like Connectivity
    std::map<QString, ComponentIndexEntry> m_components; // keyed by designator
    QHash<EntityId, Member> m_members;
    QHash<QString, int> m_tagged;      // net -> entities carrying the tag
    QHash<QString, int> m_unknownOnNet; // net -> unknown-role copper objects
    mutable std::vector<NetIndexEntry> m_netOrder;
    mutable std::vector<ComponentIndexEntry> m_compOrder;
    mutable bool m_orderDirty = true;
    bool m_built = false;
    uint64_t m_revision = 0;
};

} // namespace pcb
} // namespace viki
