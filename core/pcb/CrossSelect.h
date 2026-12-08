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

// ------------------------------------------------- E5 — the two sides, linked
//
// What a VIEW needs in order to show the link, and nothing more: which side a
// document is, which entities of it a designator owns, which designators it
// draws, which nets meet where. Every one of these is a pure function over a
// Document, so the GUI holds no second copy of the matching rules: a click in
// either canvas calls these, and the canvas never decides anything itself.
//
// "Which side" is read from the tags the importers write (S5 / sch), never from
// the file name: a `.vkd` saved from a sheet is a sheet.
enum class DocSide { None, Sheet, Board };
DocSide sideOf(const Document& doc);
const char* sideName(DocSide side); // "none" | "sheet" | "board"
// Inverse of modeDocKey() for the DECLARED kind (Document::docKind()). "drawing"
// and anything unknown answer None, so the entity-tag inference still decides.
// Bundle this with sideOf(): no caller may map a mode key to a side on its own.
DocSide sideFromDocKey(const QString& key);

// THE MODE, IN ONE WORD (card t_dbb9537f). Lex: "I can't tell which mode I am
// in (2D, schematic, PCB, 3D)". The answer is a pure function of what the
// window already knows — the document's side and whether the 3D pane is up —
// so the status-bar chip, the window title and `query ui` cannot disagree:
//   (None,  false) "DESSIN"      (None,  true) "3D — DESSIN"
//   (Sheet, false) "SCHÉMA"      (Sheet, true) "3D — SCHÉMA"
//   (Board, false) "PCB"         (Board, true) "3D — PCB"
QString modeLabel(DocSide side, bool is3d);

// The same fact in a STABLE MACHINE NAME (`query ui` -> mode.doc): "drawing" |
// "schematic" | "pcb". Never a label — a translated string must not decide what
// a harness asserts on.
const char* modeDocKey(DocSide side);

// The entities a designator owns on `doc`: everything carrying that designator
// in `sch.comp` or `pcb.comp`, in document draw order (a board component is its
// pads AND its silkscreen, exactly as M3 defines it).
std::vector<EntityId> entitiesOfComponent(const Document& doc, const QString& ref);

// The designator an entity belongs to: `sch.comp`, else `pcb.comp`, else "".
QString componentOfEntity(const Document& doc, EntityId id);

// Every distinct designator `doc` draws, sorted (case-insensitive first).
QStringList drawingRefs(const Document& doc);

// The visible diagnostic of card E5: what the two drawings do not share.
struct LinkGapPair {
    QString sheet; // the sheet's spelling
    QString board; // the board's spelling
};
struct LinkGap {
    int sheetRefs = 0;
    int boardRefs = 0;
    int matched = 0;              // identical designator on both sides
    QStringList sheetOnly;        // sorted; named, never averaged
    QStringList boardOnly;        // sorted
    // The pairs that are the SAME part written differently (hyphen vs
    // underscore, case). They stay in the two "only" lists — the gap is real
    // until someone fixes one side — but the reason is stated instead of being
    // left to the reader. This is VREG-5V / VREG_5V of the S5M0 boards.
    std::vector<LinkGapPair> nearMisses;
};
LinkGap linkGap(const Document& sheet, const Document& board);

// One net as a view can highlight it. Counts are the ones the side's own report
// prints: on a board, `pads` and `copper` are exactly NETLIST PCB's pad count
// and copper-object count for that net (same builder, same rules), so a
// highlight and the netlist can never disagree.
struct NetHit {
    QString name;                  // the name as the document spells it
    bool found = false;
    std::vector<EntityId> entities; // what the canvas highlights, draw order
    int pins = 0;                  // sheet: pin entities
    int wires = 0;                 // sheet: wire entities
    int pads = 0;                  // board: pads on the net
    int copper = 0;                // board: track/arc/via/fill/region
    int objects() const { return pins + wires + pads + copper; }
};
// Lookup is EXACT first; a case-insensitive match is accepted only when it is
// unique, and `name` then reports the document's spelling.
NetHit netOnSheet(const Document& sheet, const QString& name);
NetHit netOnBoard(const Document& board, const QString& name);

// The net ONE object stands for, from the object's own tags first: a board pad
// or copper object reads `pcb.net`; a net label / power port / port / sheet
// entry names its net in `sch.name`; a wire or a junction is looked up in the
// netlist (the union-find is the only thing that knows which conductor is on
// which node). "" when the object stands for no net.
QString netOfEntity(const Document& doc, EntityId id);

// What a CLICK on one object means for the link — the gesture rule, decided
// here so both canvases and the headless tests read the same answer:
//   * a pin, a designator or a caption belongs to its COMPONENT. The pin is the
//     only part of an Altium symbol the importer tags with `sch.comp`, and a
//     draughtsman clicking a symbol means the part — the one net under his
//     finger is one click away on its wire;
//   * every other conductor (wire, net label, power port, port, sheet entry, and
//     on a board every pad/track/via/fill/region) belongs to its NET: clicking a
//     pad to light the whole net is the everyday gesture of the card;
//   * anything else (a symbol body stroke, a free text) means nothing.
enum class LinkTarget { None, Net, Component };
struct LinkPick {
    LinkTarget target = LinkTarget::None;
    QString net; // set when target == Net
    QString ref; // set when target == Component
};
LinkPick linkPick(const Document& doc, EntityId id);

// Union of the bounds of `ids` (invalid when the list is empty).
BBox2d boundsOfEntities(const Document& doc, const std::vector<EntityId>& ids);

} // namespace pcb
} // namespace viki
