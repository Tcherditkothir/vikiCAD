#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "io/altium/PcbLibIo.h"
#include "sch/Netlist.h"

// M11 — THE ECO: what the schematic says that the board does not, ONE ENTRY PER
// CHANGE, each carrying its own stable id and its own status.
//
// The practitioner's words (verdict of 2026-11-29, t_9fec9cf5): "the heart is the
// STATUS PER ENTRY plus PARTIAL APPLICATION; configurable categories are
// secondary comfort". The lived example: "replay a partial schematic→PCB update
// cleanly — I accept the new nets, I refuse the re-placement".
//
// WHAT ALREADY EXISTED, MEASURED BEFORE WRITING THIS. `NETLIST CROSS <sch>`
// (S5, core/pcb/Connectivity) already compares the two sides net by net and
// prints counters, divergent nets, renames and unexplained pads. It is a
// REPORT: no identifier per change, no status, no component / footprint / value
// / constraint evidence, and nothing to apply. `XLINK` is the same report seen
// from the drawings. Neither can answer "apply this one and leave the rest".
// So the diff is BUILT here, on top of the same two builders (sch::Netlist and
// pcb::Connectivity), and the ECO is the thing that acts on it.
//
// THE ID IS CONTENT-DERIVED AND READABLE, never a counter: `net.add:N$9`,
// `net.rm:NetPIC24F_11`, `net.ren:NetC7`, `con.add:width/+3V3`. A second run on
// the same two files prints the same ids — that is the stability the card asks
// for, and it is what makes `ECO APPLY <id>` usable from a hand-written script.
//
// WHAT AN ENTRY CAN DO. Applicability is decided BEFORE any apply and stated in
// words, entry by entry — a refusal is never discovered halfway through:
//
//   net.add    assign the sheet's net to the board pads that exist and carry no
//              net; refused when a pad of the net does not exist on the board
//              (the part is not there) or already belongs to another net
//   net.rm     clear the net off its pads; REFUSED when the net is routed (it
//              carries copper objects) — deleting a routed net leaves copper
//              ending on nothing, which is PCBTRACKDEL's and rerouting's job
//   net.ren    rewrite `pcb.net` on the net's pads AND its copper (same copper,
//              the sheet's name); refused when a design rule is scoped
//              `InNet('<old name>')`, because renaming would silently re-target
//              that rule to nothing
//   net.chg    assign the net to the pads the sheet claims and the board lacks;
//              the pads the board has in excess are NAMED but not cleared (that
//              is another entry's business)
//   comp.rm    delete the component's entities; REFUSED when any of its nets is
//              routed — same rule as net.rm, so an ECO cannot tear a board
//   comp.add   pour the part ONTO the board from the footprint the sheet names,
//              read out of an Altium library the session was given (`ECODIFF
//              <sch> LIB <path.PcbLib|.IntLib>`) — pads, contour and designator
//              text, in ONE transaction. It stays REFUSED (with a reason that
//              names what is missing) when the sheet states no footprint, when
//              no library was named, when the library does not carry that
//              pattern, when the pattern's pad names disagree with the sheet's
//              pins, or when the session states no position: a new part has no
//              place on a board by nature, so `AT x,y [ROT deg]` is required
//              rather than guessed
//   comp.desig rename a designator: `pcb.comp` on every entity of the part, the
//              designator TEXT (Texts6), and the component table row
//   fp.chg     reported, refused: the table's PATTERN is a name, the geometry
//              behind it is not in the document
//   val.chg    applied to the component table's `value` when the board states
//              one (a vikiCAD-native board can); a board imported from a .PcbDoc
//              states no VALUE at all, and then the change is NOT diffed — the
//              report says so instead of inventing 49 entries
//   con.add    add the schematic directive as a board design rule in the set
//              "eco" (width/clearance, scoped to the directive's target)
//   con.chg    same, when a rule for that target already exists with another
//              value: the value is replaced, never averaged
//
// ONE TRANSACTION PER APPLIED ENTRY (`TransactionScope`), so one UNDO takes back
// one entry and nothing else. A refusal by one entry never cancels the others:
// `ECO APPLY ALL` applies what it can and leaves every other entry in PENDING
// with its reason (this is the card's third deliverable, and the test that pins
// it applies one entry out of three).
//
// THE SNAPSHOT IS A SNAPSHOT. Applying an entry can change what the NEXT diff
// would say (a designator rename makes nets pair differently), so the session
// keeps the states of the diff it applied and `ECODIFF` recomputes from the
// documents. Nothing here caches a second truth about the board.
namespace viki {
namespace pcb {

enum class EcoState { Pending, Applied, Refused, Skipped };
const char* ecoStateId(EcoState s); // "pending" | "applied" | "refused" | "skipped"

enum class EcoKind {
    NetAdded,
    NetRemoved,
    NetRenamed,
    NetChanged,
    ComponentAdded,
    ComponentRemoved,
    DesignatorChanged,
    FootprintChanged,
    ValueChanged,
    ConstraintAdded,
    ConstraintChanged,
};
constexpr int kEcoKindCount = 11;
const char* ecoKindId(EcoKind k);    // "net.add" — the id prefix and the JSON value
QString ecoKindLabel(EcoKind k);     // "net added" — the report's words

struct EcoEntry {
    QString id;        // stable, readable, content-derived
    EcoKind kind = EcoKind::NetAdded;
    QString subject;   // the net name / designator / "width net +3V3"
    QString action;    // what APPLY will do, in words — empty when it cannot
    QString reason;    // why APPLY cannot, in words — empty when it can
    bool applicable = false;
    EcoState state = EcoState::Pending;
    QString outcome;   // after an attempt: "done: ..." / "refused: ..."
    QStringList evidence; // named facts (counts, members), one per line

    // --- the keys an applier re-resolves from the document's own tags. Nothing
    // is applied from a stale EntityId: the diff is a snapshot and the apply
    // must find the board as it is now.
    QString designator;     // component entries: the SHEET's spelling (the target)
    QString oldDesignator;  // component entries: the BOARD's spelling
    QString net;            // board-side net a rename/removal/change works on
    QString sheetNet;       // the sheet's spelling
    QStringList pads;       // sheet-side pads, "REF.PAD", sorted
    QStringList excessPads; // board-side pads the sheet does not claim

    // --- comp.add: the pattern the sheet names and the placement the session
    // states. The pattern is re-resolved in the library at APPLY time (this is a
    // snapshot too), and the position is the ANCHOR the pour puts under the
    // component's origin — the pattern's own pads keep their offsets/rotation.
    QString footprint;
    Vec2d position;
    double rotationDeg = 0.0;

    // --- constraint entries (pcb/Constraints.h)
    QString constraintKind; // "width" | "clearance"
    QString targetKind;     // "net" | "class" | "component"
    QString target;         // the net / class / designator the directive names
    double valueMm = 0.0;
    QString valueRaw;       // the value a board rule will carry ("0.3000mm")
};

struct EcoDiff {
    QString sheetLabel;
    QString boardLabel;
    int sheetComponents = 0;
    int boardComponents = 0;
    int sheetNets = 0;
    int boardNets = 0;
    std::vector<EcoEntry> entries;
    QStringList warnings;

    int countOf(EcoKind kind) const;
    int applicableCount() const;
    int countOf(EcoState state) const;
    bool empty() const { return entries.empty(); }
    EcoEntry* byId(const QString& id);
    const EcoEntry* byId(const QString& id) const;
};

// THE GEOMETRY SOURCE of `comp.add` — an Altium footprint library (.PcbLib or
// .IntLib), named by the session and READ ONCE. It is a source, not a model: the
// reader's result (io/altium/PcbLibIo.h) is kept as it was read, and the pour
// runs through the one block model (io/altium/PcbLibBlock.h). A library that
// fails to load keeps its error and answers `loaded=false`: the diff then refuses
// `comp.add` with that reason instead of pretending there was no library.
struct EcoGeometry {
    QString path;
    bool loaded = false;
    QString error;
    PcbLibLibrary library;

    const PcbLibFootprint* find(const QString& pattern) const
    {
        return loaded ? library.find(pattern) : nullptr;
    }
    QStringList names() const { return loaded ? library.names() : QStringList(); }
};
EcoGeometry loadEcoGeometry(const QString& path);

// WHERE a `comp.add` part goes. A schematic states no board coordinate, so this
// cannot be derived: the session states it, and an entry whose session states
// none stays refused rather than landing at a convenient origin.
struct EcoPlacement {
    bool stated = false;
    Vec2d position;
    double rotationDeg = 0.0;
    QString text() const
    {
        if (!stated)
            return QStringLiteral("(none stated)");
        return QStringLiteral("(%1,%2) rot %3")
            .arg(position.x, 0, 'f', 3)
            .arg(position.y, 0, 'f', 3)
            .arg(rotationDeg, 0, 'f', 1);
    }
};

// The diff, computed from the two documents and nothing else. Pure: neither
// document is modified. `sheetLabel` / `boardLabel` are only names for the
// report (a file name, "open board"). `geometry` (optional) is the library that
// makes `comp.add` applicable; `placement` is where such a part would go.
EcoDiff buildEcoDiff(const Document& sheet, const QString& sheetLabel,
                     const Document& board, const QString& boardLabel,
                     const EcoGeometry* geometry = nullptr,
                     const EcoPlacement& placement = EcoPlacement());

// The report: counters, then one line per entry — id, status, what it will do
// (or why it cannot), and its evidence. Every number in it is measured.
QString ecoDiffToText(const EcoDiff& diff);
QJsonObject ecoDiffToJson(const EcoDiff& diff);

// Applies ONE entry to `board`, in ONE transaction. Returns false with `error`
// set when the entry is not applicable or when the board no longer matches the
// diff (the pad / net / designator it names is gone). `entry` is updated either
// way: state Applied with an `outcome`, or state Refused with the reason.
// `geometry` is the library a `comp.add` pours from — re-resolved here, never
// trusted from the diff's snapshot.
bool applyEcoEntry(Document& board, EcoEntry& entry, QString* error = nullptr,
                   const EcoGeometry* geometry = nullptr);

// The session state the commands carry (CommandContext::eco()): SESSION only,
// like the mask and the cross-selection — it dies with the run and nothing about
// it belongs in the .vkd.
struct EcoSession {
    bool valid = false;
    EcoDiff diff;
    QString sheetPath; // the file the diff was computed against (`ECODIFF` alone reuses it)
    EcoGeometry geometry;   // `ECODIFF … LIB <path>`: the library `comp.add` reads
    EcoPlacement placement; // `ECODIFF … AT x,y [ROT deg]`: where such a part goes
    void reset()
    {
        valid = false;
        diff = EcoDiff();
        sheetPath.clear();
        geometry = EcoGeometry();
        placement = EcoPlacement();
    }
};

} // namespace pcb
} // namespace viki
