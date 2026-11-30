#pragma once

#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// M3 — the cross-selection shared by a schematic sheet and a board, and the
// placement it drives.
//
// THE OBJECT THAT DOES NOT EXIST, AND WHY THAT IS SAID OUT LOUD. A .PcbDoc
// imported by S5 is a flat 2D drawing: the importer writes `pcb.comp` on every
// pad and on the designator text, and it writes no footprint ENTITY at all
// (io/PcbDocIo.h). A board component is therefore a SET of entities, and its
// position has to be DEFINED rather than read: this module defines it as the
// centre of the bounding box of the component's pads (the designator text does
// not move the anchor — it sits on the part and would drag the centre by its
// own width). Every report prints that anchor, so a reader can check the
// definition against the drawing instead of trusting it.
//
// ORDER IS PART OF THE STATE. Altium's `Reposition Selected Components` places
// in the order the components were selected; KiCad 9 has no such thing (R1, M3).
// The selection is consequently an ORDERED, de-duplicated list of designators,
// and its digest covers the order. The SET is available sorted for the
// comparisons, but it is not what REPOSITION walks.
namespace viki {
namespace pcb {

// One component of the board, as the drawing states it.
struct BoardComponent {
    QString ref;
    std::vector<EntityId> entities; // draw order: pads first, then the designator
    int pads = 0;
    BBox2d padBounds;               // union of the pads' bounds (invalid if padless)
    Vec2d anchor;                   // padBounds centre; (0,0) when padless
    QStringList nets;               // distinct pcb.net over the pads, sorted
};

// Every component of `doc`, sorted by designator. Empty when the document
// carries no `pcb.comp` tag (a schematic, a plain drawing).
std::vector<BoardComponent> boardComponents(const Document& doc);

// The component named `ref`, or nullptr. Comparison is case-sensitive: the
// board's designators are compared exactly, and a mismatch is reported by the
// caller instead of being papered over by a case fold.
const BoardComponent* findComponent(const std::vector<BoardComponent>& all, const QString& ref);

// The shared cross-selection: ordered designators, de-duplicated.
class CrossSelection {
public:
    const QStringList& refs() const { return m_refs; }
    bool empty() const { return m_refs.isEmpty(); }
    int size() const { return int(m_refs.size()); }
    // First occurrence wins, so feeding the same set twice is stable.
    void set(const QStringList& refs);
    void clear() { m_refs.clear(); }
    bool holds(const QString& ref) const { return m_refs.contains(ref); }
    // The same members as a SET (case-insensitive sort), for a comparison that
    // must not depend on order.
    QStringList sortedRefs() const;
    // sha256 (hex) over "ref\n" per designator IN SELECTION ORDER. Two
    // selections with the same members in a different order differ — they place
    // differently, so they are different states. "" for an empty selection.
    QString digest() const;

private:
    QStringList m_refs;
};

// Designators named by `ids` of a schematic document, in that order, deduped:
// reads `sch.comp` off the entities (a symbol insert carries it, and so does
// each of its pins). Empty designators are skipped — an untagged entity names
// no component and inventing one would be a guess.
QStringList designatorsOf(const Document& doc, const std::vector<EntityId>& ids);

} // namespace pcb
} // namespace viki
