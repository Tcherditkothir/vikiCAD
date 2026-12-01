#pragma once

#include <QString>

#include <vector>

#include "doc/Document.h"
#include "doc/Entity.h"

// PCB-POURS-B — WHY A MECHANISM CASE TAKES THE POURS OUT OF ITS FIXTURE.
//
// The reference boards' GND pours are the FILE'S FILL (the Regions6 copper a
// .PcbDoc states). Since PCBDRC measures a pour as copper, on its boundary
// (core/pcb/Drc.h), a new object laid inside that fill is copper inside copper:
// the probe of a case that is not about pours reads a pour as the closest object
// and the case stops measuring the mechanism it was written for. (Since
// PCB-POURS-D a route and a gloss CARVE a pour they cross — a hop whose obstacles
// are only pours is laid and the fill is cut, `pcb/Polygon.h` — but a case that
// proves a mechanism is still clearer on a board with no fill at all.)
//
// A case that proves a MECHANISM (routing, gloss, the ratsnest, the net index,
// CROSS, push-and-shove, ACTIVEROUTE) is about copper on a board, not about the
// static fill a file happens to carry, so it takes the pours out of its document
// first and says so at the call site. Nothing else moves: the nets, the pads,
// the tracks, the vias and the design model are untouched, and `removePours`
// removes ONLY `pcb.role = region | region_hole`.
//
// Removing a zone's entities does not lose the ability to re-check the pour
// path: the pour cases own it (tests/test_pcb_padstack.cpp pins the 288 pours of
// S5M0PCBA1 in the DRC counters, tests/test_pcb_polygon.cpp pins the imported
// zone's fill and its REBUILD refusal, tests/test_pcb_design.cpp pins the
// measurement, the violation and the self-consistency of a fill computed here).
//
// Returns how many entities went away, so a case can REQUIRE it saw the pours it
// meant to remove instead of assuming the fixture was poured.
inline int removePours(viki::Document& doc)
{
    std::vector<viki::EntityId> pours;
    for (const viki::EntityId id : doc.drawOrder()) {
        const viki::Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
        if (role == QLatin1String("region") || role == QLatin1String("region_hole"))
            pours.push_back(id);
    }
    if (pours.empty())
        return 0;
    doc.beginTransaction(QStringLiteral("fixture: remove the file's pours"));
    for (const viki::EntityId id : pours)
        doc.removeEntity(id);
    doc.commitTransaction();
    return int(pours.size());
}
