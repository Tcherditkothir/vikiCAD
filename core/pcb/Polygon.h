#pragma once

#include <QHash>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "geom/Vec2d.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// PCB-A4 — COPPER ZONES (polygon pours): create one, edit its contour, rebuild
// its fill against the board's effective clearances.
//
// THE MODEL IS THE FILE'S, NOT A NEW ONE. A poured zone is, in the document, a
// closed `PolylineEntity` of width 0 with `pcb.role = "region"` — exactly what
// the .PcbDoc importer already writes for Regions6 — plus one `region_hole`
// entity per cut-out. That is why a zone created here is hit from its interior
// (render/HitTest.cpp), counted as copper by PCBINSPECT NET / NETLIST, seen by
// the ratsnest and the connectivity union, and painted the way every imported
// pour already is. Nothing in the renderer, the exporter or the query engine
// needs to learn a new object.
//
// WHAT A POUR KEEPS BESIDES ITS FILL is its CONTOUR — the outline the user drew,
// which is NOT the same thing once clearances have eaten into it. It rides in the
// entity's own open tag bag (`pcb.zone.contour`, an array of [x,y]) rather than in
// a new document object, which buys three things for free: the undo journal
// already carries entity tags (one UNDO restores contour and fill together), the
// .vkd already persists them, and the Gerber exporter — which has no notion of a
// contour — cannot print one as copper. A zone is the SET of entities tagged
// `pcb.zone = <name>`: every island and every hole of it.
//
// PURS IMPORTED FROM A .PcbDoc ARE FILED AND NAMED BUT THEIR FILL IS THE FILE'S:
// the importer reads the pour's outline out of the Polygons6 record (A4) and
// tags it `pcb.zone.contour`, the same tag a zone created here carries, so an
// imported pour can be listed, measured, shown and given a name ("Z1", "Z2", …).
// What it does NOT get is a fill this module recomputes: its copper is the
// Regions6 bytes the file states, and `rebuildZones` keeps them exactly
// (`pcb.zone.imported = true` marks the difference). Replaying a fill from the
// outline would be a guess, and would move a board the CAM reference already
// agrees with (gerber-ref-diff). Editing an imported pour's outline is therefore
// refused BY NAME: the vertex would move and its fill would not, and a pour
// whose copper and outline disagree is worse than one that cannot be dragged.
//
// CLEARANCES ARE THE BOARD'S OWN. Every gap comes from the same chain PCBDRC
// resolves (Drc.h `requiredClearance`: Clearance rule → set priority → clearance
// matrix). A pair nobody answers is measured with 0 mm AND NAMED in the report;
// it is never silently assumed to be clear.
namespace viki {
namespace pcb {

// A closed loop of world points: the first point is not repeated at the end.
using Ring = std::vector<Vec2d>;

// The rules a zone is built against: the board's design model, read once. Empty
// on a document that is not a board — then no clearance is applied and every
// report says so.
struct ZoneRules {
    NetClassSet classes;
    RuleLibrary rules;
    ClearanceMatrix matrix;
};

// Reads the document's `pcb_design` object. `hasModel` is false for a drawing.
ZoneRules zoneRulesFrom(const Document& doc, bool* hasModel = nullptr);

// One piece of the fill: an outer loop and the cut-outs inside it.
struct ZoneIsland {
    Ring outer;
    std::vector<Ring> holes;
    double area = 0.0;     // mm², outer minus holes
    bool connected = true; // touches copper of the zone's own net
};

struct FillResult {
    bool ok = false;
    QString error; // a named refusal; nothing is written when it is set
    std::vector<ZoneIsland> islands;
    double area = 0.0;    // mm², every island together
    QStringList notes;    // named limitations, one per line (never silent)
};

// WHAT A CONTOUR IS ALLOWED TO ENCLOSE — the one thing a pour and a hand-drawn
// zone do not agree on, and the reason a re-fill was impossible before issue #17.
//
//   Zone  the contour is drawn by a person who is looking at the copper. A
//         contour that COVERS another net's copper is refused BY NAME: the fix
//         belongs to the person (move the outline, or pour the net that is
//         there), and clipping it silently would hide a decision they did not
//         make.
//   Pour  the contour is an OUTLINE drawn over routed copper ON PURPOSE — every
//         pour on every real board. It encloses pads and tracks of other nets by
//         definition, and its fill is that outline minus every one of them, each
//         grown by the clearance the board states. Nothing is hidden: the count
//         of what was enclosed is reported in the fill's notes.
//
// Both modes subtract the same way. Only the refusal differs.
enum class FillScope { Zone, Pour };

// The pure geometry, exposed so a test can ask the fill without writing: the
// contour minus every copper object of ANOTHER net on `layer`, each one grown by
// the clearance the board's chain states for the pair.
FillResult computeFill(const Document& doc, const ZoneRules& rules, const QString& net, int layer,
                       const Ring& contour, FillScope scope = FillScope::Zone);

// How far a fill COMPUTED HERE is from the fill a file states for the same zone
// — the instrument issue #17 asks for before anything is rewritten.
//
// `computed` is the fill this module would write (a pour fill: the contour minus
// every other net's copper); `file` is the copper the document currently holds
// for that zone (Regions6 for an imported pour). The symmetric difference is the
// copper that would MOVE if the fill were rewritten: `xorArea`, as an absolute
// area and as a fraction of the file's. Nothing is written.
struct FillAgreement {
    bool ok = false;
    QString error;      // why the comparison could not be made
    double fileArea = 0.0;     // mm², the copper the document holds for the zone
    double computedArea = 0.0; // mm², the fill computed here
    double xorArea = 0.0;      // mm², copper present on exactly one side
    double xorFraction = 0.0;  // xorArea / fileArea (1.0 = nothing in common)
    int fileIslands = 0;
    int computedIslands = 0;
    int fileHoles = 0;
    int computedHoles = 0;
    // Cut-outs of the fill that lie AROUND a pad of the zone's OWN net — a plane
    // connection (thermal relief / antipad) the file models and this engine does
    // not: a same-net pad is not an obstacle here. This is the count that says WHY
    // a re-fill is not the file's fill, when it is not.
    int fileThermalHoles = 0;
    int computedThermalHoles = 0;
    QStringList notes;
    FillResult fill; // the computed fill itself, islands and all
};

FillAgreement compareFillToFile(const Document& doc, const ZoneRules& rules, const QString& zone);

// True when two non-adjacent edges of `ring` cross (the contour the user drew
// crosses itself). `where` receives "vertex 3→4 crosses vertex 7→0".
bool selfIntersects(const Ring& ring, QString* where = nullptr);

// Signed area of a ring, mm²: positive when counter-clockwise.
double ringArea(const Ring& ring);

// ---------------------------------------------------------------- what a verb did

struct ZoneReport {
    bool ok = false;
    QString error; // the named refusal when !ok
    QString zone;  // "Z1"
    EntityId id = kInvalidEntityId; // the entity that carries the zone (first island)
    QString net;
    int layer = 0;
    int contourVertices = 0;
    double contourArea = 0.0; // mm², the outline as drawn
    double fillArea = 0.0;    // mm², after clearance clipping
    int islands = 0;
    int holes = 0;
    int orphans = 0;   // islands that touch no copper of their own net
    bool changed = false; // false: the document already said exactly this
    QString digestBefore; // netGeometryDigest of `net` before the verb
    QString digestAfter;  // … and after (equal when `changed` is false)
    QStringList messages;
};

// Create a zone: `net` must exist in the document, `layer` must be a copper
// layer, `contour` must be a simple closed loop. The contour may not COVER
// another net's copper — that is refused by name (the fix is the user's, not a
// silent clip). Near another net's copper it is legal: the fill is then inset by
// the clearance. One transaction, one undo (the caller opens it).
ZoneReport createZone(Document& doc, const ZoneRules& rules, const QString& net, int layer,
                      const Ring& contour);

// Contour edits. `zone` names a zone this module created ("Z1"); an imported
// pour has no contour and is refused by name. Each edit recomputes the fill and
// writes contour and fill together, or refuses and writes nothing.
ZoneReport moveVertex(Document& doc, const ZoneRules& rules, const QString& zone, int index,
                      const Vec2d& to);
// `after` is the index of the vertex the new one is inserted after; -1 appends.
ZoneReport insertVertex(Document& doc, const ZoneRules& rules, const QString& zone, int after,
                        const Vec2d& at);
ZoneReport removeVertex(Document& doc, const ZoneRules& rules, const QString& zone, int index);

// Recompute one zone's fill from its contour. Pure on an unmodified zone: the
// second call writes nothing and reports `changed == false`.
ZoneReport rebuildZone(Document& doc, const ZoneRules& rules, const QString& zone);

// Recompute every zone of `net` (blank = every zone this module owns).
struct RebuildReport {
    int zones = 0;         // zones this module owns that were looked at
    int rebuilt = 0;       // zones whose fill actually moved
    int unchanged = 0;     // zones already exactly right
    int refusals = 0;      // zones refused (named in `messages`)
    // Imported pours whose fill came with the file. `importedNamed` are those
    // filed under a zone name (their outline was read from Polygons6 — named,
    // measurable, but NOT recomputed); `importedKept` are those still without
    // any name, i.e. Regions6 records whose Polygons6 outline the reader could
    // not carry (none on the reference boards).
    int importedNamed = 0;
    int importedKept = 0;
    int islands = 0;
    int orphans = 0;
    double area = 0.0; // mm² of fill, every rebuilt zone
    QStringList messages;
    QStringList nets;              // nets touched, sorted
    QHash<QString, QString> digestBefore; // per net
    QHash<QString, QString> digestAfter;
};

RebuildReport rebuildZones(Document& doc, const ZoneRules& rules, const QString& net = QString());

// ------------------------------------------------------------------ addressing

// Zone names in this document, sorted by their numeric part ("Z2" after "Z10"?
// no: numerically — 1, 2, 10). Includes the pours imported from a .PcbDoc and
// filed under a name since A4: a name is a name, and LIST says which is which.
QStringList zoneNames(const Document& doc);
std::vector<EntityId> zoneEntities(const Document& doc, const QString& zone);
// The contour of a zone, empty when it has none (a document written before this
// tag existed, or a pour whose file record stated an arc).
Ring zoneContour(const Document& doc, const QString& zone);
// True when the zone's fill is the .PcbDoc's own (Regions6): its outline is
// read and carried, its copper is not recomputed and not editable.
bool zoneIsImported(const Document& doc, const QString& zone);
int zoneLayer(const Document& doc, const QString& zone);
QString zoneNet(const Document& doc, const QString& zone);
// Every entity of the document that the importer wrote as a pour (role region /
// region_hole) but that carries no `pcb.zone` tag: pours whose file record gave
// no ring this reader can carry, so they have no name, no contour and no fill
// this module will ever rewrite. (Pours that DO get a name since A4 are counted
// by `zoneNames`, not here.)
int importedPourCount(const Document& doc, const QString& net = QString());

// A digest of one net's GEOMETRY: every entity carrying `pcb.net == net`, as its
// own entity JSON (geometry AND tags), one line per entity, sorted and hashed —
// ids and draw order left out, so two documents that hold the same copper of that
// net answer the same digest. Tags ride along: a tag this card added (A4's
// `pcb.zone*`) moves it, which is why "REBUILD changed nothing" is still read
// before/after inside ONE document. This is what "moving a vertex moved this net
// and no other" is measured on.
QString netGeometryDigest(const Document& doc, const QString& net);

} // namespace pcb
} // namespace viki
